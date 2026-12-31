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
#define SELECT_ROW 2	  /* of the output, in the frame of an application */
#define SELECT_COLUMNS 60 /* its widest, label included */
#define SELECT_TITLE_MAX (sizeof(((mg_binding *)0)->label) + 16)
#define APP_NAME_MAX 64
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
	ctui_tabbar bar = {ctui_theme_unicode() ? "\357\200\250" : "[v]", tabs,
			   2, (size_t)page, NULL};

	ctui_tabbar_draw(0, &bar);
	body();
}

/* The status bar: the program on the left, tinted by the mode (yellow for the
 * demo, red after a failure), then the last failure if any; the card, then the
 * version, on the right. */
static void footer(const char *card, bool demo, bool failed, const char *notice)
{
	char label[110];
	ctui_segment left[2];
	ctui_segment right[2];
	size_t count = 1;

	snprintf(label, sizeof(label), "%s%.90s", demo ? "demo " : "", card);
	left[0] = (ctui_segment){
	    "mixer-gpd",
	    failed ? CTUI_TONE_BAD : (demo ? CTUI_TONE_BUSY : CTUI_TONE_OK),
	    true};
	if (*notice)
		left[count++] = (ctui_segment){notice, CTUI_TONE_BAD, false};
	right[0] = (ctui_segment){label, CTUI_TONE_BAR, false};
	right[1] = (ctui_segment){MIXER_VERSION, CTUI_TONE_DARK, false};
	ctui_statusbar_draw(LINES - 1, left, count, right, 2);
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
	size_t speaker;	  /* item of the frame holding the checkbox */
	bool app_outputs; /* the daemon knows the outputs of the applications */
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
		if (c.direction == MG_APP && !list->apps++) {
			char label[MG_OUTPUT_LABEL_MAX];

			list->first_app = list->count;
			list->app_outputs =
			    mg_app_output_label(m, i, label, sizeof(label)) ==
			    0;
		}
		list->indices[list->count++] = i;
	}
}

/* The select box of an application, open: it lists the outputs there were when
 * it opened. */
typedef struct {
	bool open;
	char app[APP_NAME_MAX];
	mg_app_output outputs[MG_APP_OUTPUTS_MAX];
	const char *labels[MG_APP_OUTPUTS_MAX];
	char title[SELECT_TITLE_MAX];
	ctui_field field;
	ctui_form form;
	ctui_rect area; /* where it was drawn */
} output_box;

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
	output_box box;
	/* the closed select boxes drawn, for the mouse */
	struct {
		size_t item;
		int row;
	} selects[CONTROLS_MAX];
	size_t select_count;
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

static bool has_select(const page_list *list, size_t i)
{
	return list->app_outputs && i >= list->first_app;
}

/* Rows of the frame of item i: one more for a checkbox, or for the output of
 * an application. */
static int item_rows(const page_list *list, size_t i)
{
	return ROWS_PER_CONTROL +
	       ((list->has_ext && i == list->speaker) || has_select(list, i));
}

static int select_width(void)
{
	return COLS - 8 < SELECT_COLUMNS ? COLS - 8 : SELECT_COLUMNS;
}

/* A select box of one row, with the keys that open it in its label when there
 * is room for them. */
static void make_select(const ui_state *u, ctui_form *form, ctui_field *field,
			char title[SELECT_TITLE_MAX], bool keys)
{
	const mg_binding *key = &u->settings->bindings[MG_ACT_DEVICE];
	ctui_rect label;
	ctui_rect control;

	snprintf(title, SELECT_TITLE_MAX, "[%s] Output", key->label);
	field->label = title;
	ctui_form_init(form, field, 1);
	if (!keys || !key->count ||
	    !ctui_form_slot(form, 0, select_width(), &label, &control))
		snprintf(title, SELECT_TITLE_MAX, "Output");
}

/* The output of an application, in its frame. */
static void draw_output(ui_state *u, size_t item, size_t index, int row,
			bool lit)
{
	char label[MG_OUTPUT_LABEL_MAX];
	char title[SELECT_TITLE_MAX];
	const char *option = label;
	ctui_field field = ctui_field_select(title, &option, 1, 0);
	ctui_form form;

	if (mg_app_output_label(u->mixer, index, label, sizeof(label)) < 0)
		return;
	make_select(u, &form, &field, title, lit);
	form.blurred = true;
	ctui_form_draw(&form, row, 4, select_width(), 1);
	body();
	u->selects[u->select_count].item = item;
	u->selects[u->select_count++].row = row;
}

/* The open box over the page, higher than its row when the screen ends too
 * soon below. */
static void draw_box(ui_state *u, size_t sel)
{
	output_box *box = &u->box;
	int height = (int)box->field.option_count + 3;
	int row = FIRST_ROW;

	if (!box->open)
		return;
	for (size_t i = 0; i < u->select_count; i++)
		if (u->selects[i].item == sel)
			row = u->selects[i].row;
	if (row > LINES - 1 - height)
		row = LINES - 1 - height;
	if (row < 0)
		row = 0;
	/* it may not be on its own row any more */
	mvhline(row, 4, ' ', COLS - 8);
	box->area = (ctui_rect){row, 4, height, select_width()};
	ctui_form_draw(&box->form, row, 4, box->area.width, height);
	body();
}

/* One control in a frame of its own, titled by its name; the frame of the
 * selected control is lit. ext is the checkbox it holds, on a row of its own.
 */
static void draw_control(const mg_control *c, const mg_control *ext, int y,
			 int rows, bool lit)
{
	int x = 2;
	int w = COLS - 4;
	int inner = w - 4;
	int width = inner - PERCENT_COLUMNS - STATE_COLUMNS;
	const char *state = "";

	if (width > BAR_MAX)
		width = BAR_MAX;
	ctui_frame_draw(y, x, rows, w, lit, false, c->name);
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
	if (list->apps && hw && rows_between(list, 0, hw) <= area)
		fixed = hw;
	for (size_t i = 0; i < fixed; i++) {
		mg_control c;

		if (mg_read(u->mixer, list->indices[i], &c) == 0)
			draw_control(
			    &c,
			    has_ext && !strcmp(c.name, "Speaker") ? &ext : NULL,
			    top, item_rows(list, i), i == sel);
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
		    row, need, i == sel);
		if (has_select(list, i))
			draw_output(u, i, list->indices[i], row + SELECT_ROW,
				    i == sel);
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
/* The keys are for the output of an application while one is selected. */
static void draw_destination(const ui_state *u, bool keys)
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
	if (keys && key->count)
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
	u->select_count = 0;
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
	draw_destination(u, !list->count || !has_select(list, sel));
	draw_signals(u, dt);
	draw_controls(u, list, sel);
	footer(u->card, u->demo, u->result != 0, u->notice);
	draw_box(u, sel);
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

/* Opens the select box of the application of an item. */
static void open_box(ui_state *u, const page_list *list, size_t item)
{
	output_box *box = &u->box;
	size_t index = list->indices[item];
	size_t chosen = 0;
	size_t count = mg_app_outputs(u->mixer, index, box->outputs, &chosen);
	mg_control c;

	if (!count || mg_read(u->mixer, index, &c) < 0)
		return;
	for (size_t i = 0; i < count; i++)
		box->labels[i] = box->outputs[i].label;
	snprintf(box->app, sizeof(box->app), "%s", c.name);
	box->field = ctui_field_select(NULL, box->labels, count, chosen);
	make_select(u, &box->form, &box->field, box->title, true);
	box->form.dropdown = true;
	box->form.pending = chosen;
	box->open = true;
}

/* The item of the application the box is for, or the count of items. */
static size_t box_item(const ui_state *u, const page_list *list)
{
	for (size_t i = list->first_app; list->apps && i < list->count; i++) {
		mg_control c;

		if (mg_read(u->mixer, list->indices[i], &c) == 0 &&
		    !strcmp(c.name, u->box.app))
			return i;
	}
	return list->count;
}

/* After a key or a click: chooses the output, and follows the box closing. */
static void box_event(ui_state *u, const page_list *list, ctui_form_event event)
{
	const output_box *box = &u->box;
	size_t item = box_item(u, list);

	if (event == CTUI_FORM_CHANGED && item < list->count)
		note(u,
		     mg_app_output_set(u->mixer, list->indices[item],
				       box->outputs[box->field.choice].what));
	u->box.open = box->form.dropdown;
}

/* Keeps the selection on the application of the open box, whatever comes and
 * goes before it; the box closes when the application leaves. */
static void follow_box(ui_state *u, const page_list *list)
{
	size_t item;

	if (!u->box.open)
		return;
	item = box_item(u, list);
	if (item < list->count)
		u->selected[u->page] = item;
	else
		u->box.open = false;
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
		if (list->count && has_select(list, *sel)) {
			open_box(u, list, *sel);
			break;
		}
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

/* A click on the select box of an application opens it; when one is open, it
 * chooses in it or closes it. */
static void click(ui_state *u, const page_list *list, int y, int x)
{
	output_box *box = &u->box;

	if (box->open) {
		box_event(u, list,
			  ctui_form_click(&box->form, box->area.width,
					  box->area.height, y - box->area.y,
					  x - box->area.x));
		return;
	}
	for (size_t i = 0; i < u->select_count; i++) {
		if (y != u->selects[i].row || x < 4 || x >= 4 + select_width())
			continue;
		u->selected[u->page] = u->selects[i].item;
		open_box(u, list, u->selects[i].item);
	}
}

/* The mouse serves the shortcuts dialog and the select boxes. */
static void handle_mouse(ui_state *u, const page_list *list)
{
	MEVENT event;

	/* one KEY_MOUSE can stand for several queued events */
	while (getmouse(&event) == OK) {
		if (u->help.open)
			mg_help_mouse(&u->help, event.y, event.x, event.bstate,
				      LINES, COLS);
		else if (event.bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED))
			click(u, list, event.y, event.x);
	}
}

/* Returns false when the user quits; the open dialog or box takes the keys. */
static bool handle_input(ui_state *u, const page_list *list, int key)
{
	if (key == KEY_MOUSE) {
		handle_mouse(u, list);
		return true;
	}
	if (u->help.open) {
		mg_help_key(&u->help, key, LINES, COLS);
		return true;
	}
	if (u->box.open) {
		ctui_form_event event = ctui_form_key(&u->box.form, key);

		if (event == CTUI_FORM_NONE &&
		    mg_config_action(u->settings, key) == MG_ACT_REDRAW)
			clearok(stdscr, TRUE);
		box_event(u, list, event);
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
		follow_box(&u, &list);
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
