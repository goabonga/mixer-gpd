/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/ui.h"

#include "mixer_gpd/help.h"
#include "mixer_gpd/version.h"

#include <ctui/ctui.h>
#include <errno.h>
#include <locale.h>
#include <ncurses.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MIN_ROWS 12
#define MIN_COLS 44
#define FRAME_MS 100
#define ESCAPE_MS 25 /* how long Esc waits for the rest of a sequence */
#define VOLUME_STEP 5
#define CONTROLS_MAX 32
#define BAR_MAX 64
#define TITLE_ROW 2
#define SIGNAL_ROW 3
#define SIGNAL_ROWS 4
#define FIRST_ROW 7
#define ROWS_PER_CONTROL 3
#define PERCENT_COLUMNS 5
#define STATE_COLUMNS 8
#define HEADING_ROWS 2 /* a blank row, then the heading */
#define METER_NUMBERS 9

static volatile sig_atomic_t quit;

static void interrupted(int signal)
{
	(void)signal;
	quit = 1;
}

static void paint(int attr)
{
	attrset((attr_t)attr);
}

static void body(void)
{
	paint(ctui_attr(CTUI_PAIR_BODY, false));
}

static double seconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void header(int page)
{
	static const ctui_tab tabs[] = {
	    {NULL, NULL, "Output", true, false},
	    {NULL, NULL, "Input", true, false},
	};
	/* a speaker icon (Nerd Font) in UTF-8 locales, a tag otherwise */
	ctui_tabbar bar = {
	    ctui_theme_unicode() ? "\357\200\250" : "[v]", tabs, 2,
	    (size_t)page,
	    COLS >= 76 ? "+/- volume  m mute  o output/input  q quit" : NULL};

	ctui_tabbar_draw(0, &bar);
	body();
}

/* The status bar: the program and its version on the left, tinted by the mode
 * (yellow for the demo, red after a failure), then the last failure if any;
 * the card on the right. */
static void footer(const char *card, bool demo, bool failed, const char *notice)
{
	char label[110];
	ctui_segment left[3];
	ctui_segment right[1];
	size_t count = 2;

	snprintf(label, sizeof(label), "%s%.90s", demo ? "demo " : "", card);
	left[0] = (ctui_segment){
	    "mixer-gpd",
	    failed ? CTUI_TONE_BAD : (demo ? CTUI_TONE_BUSY : CTUI_TONE_OK),
	    true};
	left[1] = (ctui_segment){"v" MIXER_VERSION, CTUI_TONE_BAR, false};
	if (*notice)
		left[count++] = (ctui_segment){notice, CTUI_TONE_BAD, false};
	right[0] = (ctui_segment){label, CTUI_TONE_BAR, false};
	ctui_statusbar_draw(LINES - 1, left, count, right, 1);
	body();
}

/* The gauge of a control at column x, and its percentage. */
static void gauge(int row, int x, const mg_control *control, int width)
{
	char percent[8];

	if (!control->volume_available) {
		paint(ctui_attr(CTUI_PAIR_MUTED, false));
		mvaddstr(row, x,
			 control->status ? "Volume unknown"
					 : "Switch only (no volume)");
	} else {
		ctui_gauge_draw(row, x, width, !control->muted,
				control->percent, 100);
		snprintf(percent, sizeof(percent), " %3d%%", control->percent);
		paint(ctui_attr(CTUI_PAIR_BODY, true));
		mvaddstr(row, x + width, percent);
	}
	body();
}

static const char *meter_message(int status)
{
	switch (status) {
	case 0:
		return "starting capture...";
	case -ECANCELED:
		return "meters disabled (--no-meters)";
	case -ENOTSUP:
		return "OUT unavailable: mixer-daemon not running "
		       "(systemctl enable --now mixer-daemon.socket) "
		       "or use --output-monitor PCM";
	case -ETIMEDOUT:
		return "no samples received (check capture device)";
	default:
		return mg_error(status);
	}
}

/* One IN / OUT row at column x, inner columns wide: the label, a horizontal
 * ctui meter and the numbers. */
static void signal_row(int row, int x, int inner, bool input, ctui_meter *meter,
		       const mg_level *level, double dt)
{
	int width = inner - 4 - METER_NUMBERS;

	paint(ctui_attr(CTUI_PAIR_BODY, true));
	mvaddstr(row, x, input ? "IN  " : "OUT ");
	if (level->status <= 0) {
		paint(ctui_attr(CTUI_PAIR_MUTED, false));
		addnstr(meter_message(level->status), inner - 4);
		body();
		return;
	}
	if (width > BAR_MAX)
		width = BAR_MAX;
	ctui_meter_place(meter, row, x + 4, width, 1);
	ctui_meter_set_db(meter, level->rms_db, dt);
	if (level->peak_db > meter->peak.db)
		meter->peak.db = level->peak_db;
	/* the clip indicator follows the one-second hold of the meter module */
	meter->clip = level->clipping;
	ctui_meter_draw(meter);
	paint(ctui_attr(level->clipping ? CTUI_PAIR_GAUGE_RED : CTUI_PAIR_BODY,
			level->clipping));
	move(row, x + 4 + width);
	printw(" %5.1f%s", level->rms_db, level->clipping ? " !" : " dB");
	body();
}

typedef struct {
	size_t indices[CONTROLS_MAX];
	size_t count;
	size_t first_app;
	size_t apps;
	/* "Ext Spk" is a checkbox in the frame of "Speaker", not a control */
	bool has_ext;
	size_t ext_index;
	size_t speaker; /* item of the frame holding the checkbox */
} page_list;

/* The controls shown on a page; the players follow the capture controls. */
static void collect(mg_mixer *m, int page, page_list *list, char *notice,
		    size_t notice_size)
{
	*list = (page_list){.speaker = (size_t)-1};
	for (size_t i = 0; i < mg_count(m) && list->count < CONTROLS_MAX; i++) {
		mg_control c;
		int rc = mg_read(m, i, &c);

		if (rc < 0) {
			snprintf(notice, notice_size, "Cannot read control: %s",
				 mg_error(rc));
			continue;
		}
		if (c.direction != (page ? MG_INPUT : MG_OUTPUT) &&
		    !(page && c.direction == MG_APP))
			continue;
		if (c.direction == MG_OUTPUT && !strcmp(c.name, "Ext Spk") &&
		    c.switch_available) {
			list->has_ext = true;
			list->ext_index = i;
			continue;
		}
		if (c.direction == MG_OUTPUT && !strcmp(c.name, "Speaker"))
			list->speaker = list->count;
		if (c.direction == MG_APP && !list->apps++)
			list->first_app = list->count;
		list->indices[list->count++] = i;
	}
}

typedef struct {
	mg_mixer *mixer;
	const mg_config *settings;
	mg_help help;
	const char *card;
	bool demo;
	mg_meter *meter;
	ctui_meter in_meter;
	ctui_meter out_meter;
	size_t selected[2];
	size_t scroll[2]; /* first visible control of the scrolling list */
	int page;
	char notice[160];
	int result;
	double last_frame;
} ui_state;

static void draw_scrollbar(int y, int x, int height, size_t count,
			   size_t visible, size_t offset)
{
	ctui_scrollbar bar = {0};

	ctui_scrollbar_set(&bar, count, visible, offset);
	ctui_scrollbar_place(&bar, y, x, height);
	ctui_scrollbar_draw(&bar, false);
}

/* Rows of the frame of item i: the one holding a checkbox has one more. */
static int item_rows(const page_list *list, size_t i)
{
	return ROWS_PER_CONTROL + (list->has_ext && i == list->speaker ? 1 : 0);
}

/* One control in a frame of its own, titled by its name; the frame of the
 * selected control is lit. ext is the checkbox it holds, on a row of its own.
 */
static void draw_control(const mg_control *c, const mg_control *ext, int y,
			 bool lit)
{
	int x = 2;
	int w = COLS - 4;
	int inner = w - 4;
	int width = inner - PERCENT_COLUMNS - STATE_COLUMNS;
	const char *state = "";

	if (width > BAR_MAX)
		width = BAR_MAX;
	ctui_frame_draw(y, x, ROWS_PER_CONTROL + (ext ? 1 : 0), w, lit, false,
			c->name);
	if (c->status)
		state = c->switch_available && c->muted ? "MUTED" : c->status;
	else if (c->switch_available)
		state = c->muted ? "MUTED" : "ON";
	gauge(y + 1, x + 2, c, width);
	paint(ctui_attr(c->muted ? CTUI_PAIR_ERROR : CTUI_PAIR_BODY, lit));
	mvaddnstr(y + 1, x + 2 + width + PERCENT_COLUMNS + 1, state,
		  STATE_COLUMNS - 1);
	body();
	if (ext) {
		char box[32];

		snprintf(box, sizeof(box), "[%c] %s", ext->muted ? ' ' : 'x',
			 ext->name);
		mvaddnstr(y + 2, x + 2, box, inner);
	}
}

/* Rows taken by the controls from first to last, heading included. */
static int rows_between(const page_list *list, size_t first, size_t last)
{
	int rows = 0;

	for (size_t i = first; i <= last; i++)
		rows += item_rows(list, i);
	if (list->apps && last >= list->first_app)
		rows += HEADING_ROWS;
	return rows;
}

/* The controls of the page, one frame each. The ones of the card stay in
 * place; the players of the daemon are a list of their own, under a heading,
 * and the only one that scrolls. A terminal too short for both scrolls them
 * as one list. */
static void draw_controls(ui_state *u, const page_list *list, size_t sel)
{
	int end = LINES - 1;
	int area = end - FIRST_ROW;
	size_t hw = list->apps ? list->first_app : list->count;
	size_t fixed = 0;
	int top = FIRST_ROW;
	size_t *scroll = &u->scroll[u->page];
	size_t drawn = 0;
	mg_control ext;
	bool has_ext = false;
	int row;

	if (!list->count) {
		paint(ctui_attr(CTUI_PAIR_MUTED, false));
		mvaddnstr(FIRST_ROW, 2,
			  u->page ? "No capture controls exposed by this card"
				  : "No playback controls exposed by this card",
			  COLS - 3);
		body();
		return;
	}
	if (list->has_ext && mg_read(u->mixer, list->ext_index, &ext) == 0)
		has_ext = true;
	/* the card controls stay in place when the players keep room for a
	 * heading and one frame */
	if (list->apps && hw &&
	    rows_between(list, 0, hw - 1) + HEADING_ROWS + ROWS_PER_CONTROL <=
		area)
		fixed = hw;
	for (size_t i = 0; i < fixed; i++) {
		mg_control c;

		if (mg_read(u->mixer, list->indices[i], &c) == 0)
			draw_control(
			    &c,
			    has_ext && !strcmp(c.name, "Speaker") ? &ext : NULL,
			    top, i == sel);
		top += item_rows(list, i);
	}
	row = top;
	if (*scroll < fixed)
		*scroll = fixed;
	if (sel >= fixed && sel < *scroll)
		*scroll = sel;
	while (sel >= fixed && *scroll < sel &&
	       rows_between(list, *scroll, sel) > end - top)
		(*scroll)++;
	for (size_t i = *scroll; i < list->count; i++) {
		bool heading =
		    list->apps && (i == list->first_app ||
				   (i == *scroll && *scroll > list->first_app));
		int need = item_rows(list, i);
		mg_control c;

		/* a terminal too short for the heading still shows the control
		 */
		if (heading && row + HEADING_ROWS + need > end)
			heading = false;
		if (row + need > end)
			break;
		if (heading) {
			/* a blank row, then the heading */
			paint(ctui_attr(CTUI_PAIR_HEADING, true));
			mvaddnstr(row + 1, 2, "Applications", COLS - 3);
			body();
			row += HEADING_ROWS;
		}
		if (mg_read(u->mixer, list->indices[i], &c) < 0)
			continue;
		draw_control(
		    &c, has_ext && !strcmp(c.name, "Speaker") ? &ext : NULL,
		    row, i == sel);
		row += need;
		drawn++;
	}
	if (drawn < list->count - fixed)
		draw_scrollbar(top, COLS - 2, end - top, list->count - fixed,
			       drawn, *scroll - fixed);
}

/* The IN and OUT levels in a frame of their own, which is not selectable. */
static void draw_signals(ui_state *u, double dt)
{
	mg_level in;
	mg_level out;
	double rms;
	double peak;
	bool clipped;

	mg_meter_read(u->meter, true, &in);
	if (mg_output_level(u->mixer, &rms, &peak, &clipped))
		out = (mg_level){peak, rms, clipped, 1};
	else
		mg_meter_read(u->meter, false, &out);
	ctui_frame_draw(SIGNAL_ROW, 2, SIGNAL_ROWS, COLS - 4, false, false,
			u->demo ? "Signal (simulated)" : "Signal");
	signal_row(SIGNAL_ROW + 1, 4, COLS - 8, true, &u->in_meter, &in, dt);
	signal_row(SIGNAL_ROW + 2, 4, COLS - 8, false, &u->out_meter, &out, dt);
	body();
}

/* Where the daemon plays or records, at the right of the title of the page. */
static void draw_destination(const ui_state *u)
{
	const mg_binding *key = &u->settings->bindings[MG_ACT_DEVICE];
	char label[MG_OUTPUT_LABEL_MAX];
	char text[MG_OUTPUT_LABEL_MAX + sizeof(key->label) + 4];
	int room = COLS - 2 - 26 - 2; /* what the title leaves free */

	if (room < 8 ||
	    (u->page ? mg_input_label(u->mixer, label, sizeof(label))
		     : mg_output_label(u->mixer, label, sizeof(label))))
		return;
	/* the keys that change it, when there are any */
	if (key->count)
		snprintf(text, sizeof(text), "[%s] %s", key->label, label);
	else
		snprintf(text, sizeof(text), "%s", label);
	paint(ctui_attr(CTUI_PAIR_MUTED, false));
	mvaddnstr(TITLE_ROW, COLS - 2 - room, text, room);
	body();
}

static void draw(ui_state *u, const page_list *list, double dt)
{
	size_t sel = u->selected[u->page];

	erase();
	if (LINES < MIN_ROWS || COLS < MIN_COLS) {
		mvprintw(0, 0, "Resize to 44x12; %s quits",
			 u->settings->bindings[MG_ACT_QUIT].label);
		mg_help_draw(&u->help);
		return;
	}
	header(u->page);
	mvaddstr(TITLE_ROW, 2,
		 u->page ? "Input / capture volume"
			 : "Output / playback volume");
	draw_destination(u);
	draw_signals(u, dt);
	draw_controls(u, list, sel);
	footer(u->card, u->demo, u->result != 0, u->notice);
	mg_help_draw(&u->help);
}

/* Space flips the checkbox held by the frame of the selected control. */
static void toggle_checkbox(ui_state *u, const page_list *list, size_t sel)
{
	mg_control c;
	int rc;

	if (!list->has_ext || mg_read(u->mixer, list->indices[sel], &c) < 0 ||
	    strcmp(c.name, "Speaker") != 0)
		return;
	rc = mg_change(u->mixer, list->ext_index, 0, true);
	snprintf(u->notice, sizeof(u->notice), "%s",
		 rc < 0 ? mg_error(rc) : "");
}

/* Notes the failure of a change, or forgets the last one. */
static void note(ui_state *u, int rc)
{
	snprintf(u->notice, sizeof(u->notice), "%s",
		 rc < 0 ? mg_error(rc) : "");
}

/* Returns false when the user quits. */
static bool handle_key(ui_state *u, const page_list *list, int key)
{
	size_t *sel = &u->selected[u->page];

	switch (mg_config_action(u->settings, key)) {
	case MG_ACT_HELP:
		mg_help_open(&u->help);
		break;
	case MG_ACT_QUIT:
		return false;
	case MG_ACT_OUTPUT_PAGE:
		u->page = 0;
		break;
	case MG_ACT_INPUT_PAGE:
		u->page = 1;
		break;
	case MG_ACT_SWITCH_PAGE:
		u->page = !u->page;
		break;
	case MG_ACT_UP:
		if (*sel)
			(*sel)--;
		break;
	case MG_ACT_DOWN:
		if (*sel + 1 < list->count)
			(*sel)++;
		break;
	case MG_ACT_REDRAW:
		clearok(stdscr, TRUE);
		break;
	case MG_ACT_DEVICE:
		note(u, u->page ? mg_input_next(u->mixer)
				: mg_output_next(u->mixer));
		break;
	case MG_ACT_CHECKBOX:
		if (list->count)
			toggle_checkbox(u, list, *sel);
		break;
	case MG_ACT_VOLUME_UP:
		if (list->count)
			note(u, mg_change(u->mixer, list->indices[*sel],
					  VOLUME_STEP, false));
		break;
	case MG_ACT_VOLUME_DOWN:
		if (list->count)
			note(u, mg_change(u->mixer, list->indices[*sel],
					  -VOLUME_STEP, false));
		break;
	case MG_ACT_MUTE:
		if (list->count)
			note(u,
			     mg_change(u->mixer, list->indices[*sel], 0, true));
		break;
	case MG_ACT_COUNT:
		break;
	}
	return true;
}

/* The mouse only serves the shortcuts dialog. */
static void handle_mouse(ui_state *u)
{
	MEVENT event;

	/* one KEY_MOUSE can stand for several queued events */
	while (getmouse(&event) == OK)
		mg_help_mouse(&u->help, event.y, event.x, event.bstate, LINES,
			      COLS);
}

/* Returns false when the user quits; the open dialog takes the keys. */
static bool handle_input(ui_state *u, const page_list *list, int key)
{
	if (key == KEY_MOUSE) {
		handle_mouse(u);
		return true;
	}
	if (u->help.open) {
		mg_help_key(&u->help, key, LINES, COLS);
		return true;
	}
	return handle_key(u, list, key);
}

int mg_ui(mg_mixer *m, const char *card, bool demo,
	  const mg_meter_config *config, mg_config *settings)
{
	ui_state u = {.mixer = m,
		      .settings = settings,
		      .card = card,
		      .demo = demo,
		      .notice = ""};

	u.meter = mg_meter_open(config);
	if (!u.meter) {
		fputs("Cannot initialize signal meters\n", stderr);
		return 1;
	}
	setlocale(LC_ALL, "");
	signal(SIGINT, interrupted);
	signal(SIGTERM, interrupted);
	initscr();
	cbreak();
	noecho();
	keypad(stdscr, TRUE);
	curs_set(0);
	timeout(FRAME_MS);
	set_escdelay(ESCAPE_MS);
	mouseinterval(0);
	mousemask(ALL_MOUSE_EVENTS, NULL);
	mg_config_apply(settings);
	mg_help_bind(settings);
	ctui_meter_init(&u.in_meter, false);
	ctui_meter_init(&u.out_meter, false);
	u.last_frame = seconds();
	while (!quit) {
		page_list list;
		double now = seconds();
		int rc = mg_refresh(m);

		if (rc < 0) {
			snprintf(u.notice, sizeof(u.notice),
				 "Mixer disconnected: %s", mg_error(rc));
			u.result = 1;
		}
		collect(m, u.page, &list, u.notice, sizeof(u.notice));
		if (list.count && u.selected[u.page] >= list.count)
			u.selected[u.page] = list.count - 1;
		ctui_style_begin(&settings->style);
		draw(&u, &list, now - u.last_frame);
		ctui_style_end();
		u.last_frame = now;
		refresh();
		if (u.result || !handle_input(&u, &list, getch()))
			break;
	}
	mg_help_bind(NULL);
	endwin();
	mg_meter_close(u.meter);
	return u.result;
}
