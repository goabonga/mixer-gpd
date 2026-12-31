/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The shortcuts dialog: what it lists and what closes it. `test_help --close
 * LINES COLS` prints the cell "y x" of its close button, for the
 * pseudo-terminal tests.
 */

#include "check.h"

#include "mixer_gpd/help.h"

#include <stdlib.h>
#include <string.h>

enum { ROWS = 24, COLUMNS = 80, ESC = 27 };

/* The cell of the close button of a dialog on a lines x cols screen. */
static bool close_cell(int lines, int cols, int *y, int *x)
{
	mg_help help;
	ctui_rect box;
	int rows;
	int columns;

	mg_help_open(&help);
	if (!ctui_helpview_geometry(&help.view, lines, cols, &box, &rows,
				    &columns))
		return false;
	for (int cx = box.x; cx < box.x + box.width; cx++)
		if (ctui_helpview_click(&help.view, lines, cols, box.y, cx) !=
		    CTUI_DIALOG_OPEN) {
			*y = box.y;
			*x = cx;
			return true;
		}
	return false;
}

/* The keys the dialog shows for the shortcut described so, or NULL. */
static const char *keys_of(const mg_help *help, const char *description)
{
	for (size_t g = 0; g < help->view.group_count; g++) {
		const ctui_help_group *group = &help->view.groups[g];

		for (size_t i = 0; i < group->count; i++)
			if (!strcmp(group->entries[i].description, description))
				return group->entries[i].keys;
	}
	return NULL;
}

static void test_open(void)
{
	mg_help help = {0};

	CHECK(!help.open);
	mg_help_open(&help);
	CHECK(help.open);
	CHECK(strcmp(help.view.title, "Keyboard shortcuts") == 0);
	CHECK(ctui_helpview_lines(&help.view) > 0);
}

/* The same key opens the select box of an application. */
static void test_device_key(void)
{
	mg_help help;

	mg_help_open(&help);
	CHECK(strcmp(keys_of(&help, "Output or microphone"), "o") == 0);
	CHECK(strcmp(keys_of(&help, "Application output"), "o") == 0);
}

static void test_every_action_is_listed(void)
{
	mg_config config;
	mg_help help;

	mg_config_default(&config);
	mg_help_open(&help);
	for (size_t a = 0; a < MG_ACT_COUNT; a++) {
		bool listed = false;

		for (size_t g = 0; g < help.view.group_count; g++) {
			const ctui_help_group *group = &help.view.groups[g];

			for (size_t i = 0; i < group->count; i++)
				if (!strcmp(group->entries[i].keys,
					    config.bindings[a].label))
					listed = true;
		}
		CHECK(listed);
		if (!listed)
			fprintf(stderr, "  action %zu: %s\n", a,
				config.bindings[a].label);
	}
	CHECK(strcmp(keys_of(&help, "Show the shortcuts"), "F1 / ?") == 0);
	CHECK(strcmp(keys_of(&help, "Close the shortcuts"), "Esc") == 0);
	CHECK(strcmp(keys_of(&help, "Volume up 5 %"), "+ / Right") == 0);
	CHECK(strcmp(keys_of(&help, "Quit"), "q") == 0);
}

static void test_closing_keys(void)
{
	const int keys[] = {ESC, '\n', 'q', '?', KEY_F(1)};

	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		mg_help help;

		mg_help_open(&help);
		mg_help_key(&help, keys[i], ROWS, COLUMNS);
		CHECK(!help.open);
	}
}

static void test_other_keys_keep_it_open(void)
{
	mg_help help;

	mg_help_open(&help);
	mg_help_key(&help, KEY_DOWN, ROWS, COLUMNS);
	mg_help_key(&help, KEY_NPAGE, ROWS, COLUMNS);
	mg_help_key(&help, 'm', ROWS, COLUMNS);
	/* no key within the frame */
	mg_help_key(&help, ERR, ROWS, COLUMNS);
	CHECK(help.open);
}

static void test_close_button(void)
{
	mg_help help;
	int y = 0;
	int x = 0;

	CHECK(close_cell(ROWS, COLUMNS, &y, &x));
	mg_help_open(&help);
	mg_help_mouse(&help, y, x, BUTTON1_PRESSED, ROWS, COLUMNS);
	CHECK(!help.open);
	mg_help_open(&help);
	mg_help_mouse(&help, y, x, BUTTON1_CLICKED, ROWS, COLUMNS);
	CHECK(!help.open);
}

static void test_other_clicks_and_wheel_keep_it_open(void)
{
	mg_help help;
	int y = 0;
	int x = 0;

	CHECK(close_cell(ROWS, COLUMNS, &y, &x));
	mg_help_open(&help);
	mg_help_mouse(&help, y + 2, x - 4, BUTTON1_PRESSED, ROWS, COLUMNS);
	mg_help_mouse(&help, y, x, BUTTON5_PRESSED, ROWS, COLUMNS);
	mg_help_mouse(&help, y, x, BUTTON4_PRESSED, ROWS, COLUMNS);
	mg_help_mouse(&help, y, x, BUTTON1_RELEASED, ROWS, COLUMNS);
	CHECK(help.open);
}

static void test_bound_shortcuts(void)
{
	mg_config config;
	mg_help help;

	mg_config_default(&config);
	config.bindings[MG_ACT_HELP] =
	    (mg_binding){.keys = {'h'}, .count = 1, .label = "h"};
	config.bindings[MG_ACT_MUTE] = (mg_binding){.label = "Disabled"};
	mg_help_bind(&config);
	mg_help_open(&help);
	CHECK(strcmp(keys_of(&help, "Show the shortcuts"), "h") == 0);
	CHECK(strcmp(keys_of(&help, "Mute or unmute"), "Disabled") == 0);
	CHECK(strcmp(keys_of(&help, "Quit"), "q") == 0);
	mg_help_key(&help, KEY_F(1), ROWS, COLUMNS);
	CHECK(help.open);
	mg_help_key(&help, 'h', ROWS, COLUMNS);
	CHECK(!help.open);
	mg_help_bind(NULL);
	mg_help_open(&help);
	CHECK(strcmp(keys_of(&help, "Show the shortcuts"), "F1 / ?") == 0);
}

static void test_closed_dialog_ignores_events(void)
{
	mg_help help = {0};

	mg_help_key(&help, KEY_DOWN, ROWS, COLUMNS);
	mg_help_mouse(&help, 0, 0, BUTTON1_PRESSED, ROWS, COLUMNS);
	CHECK(!help.open);
}

int main(int argc, char **argv)
{
	if (argc == 4 && strcmp(argv[1], "--close") == 0) {
		int y;
		int x;

		if (!close_cell((int)strtol(argv[2], NULL, 10),
				(int)strtol(argv[3], NULL, 10), &y, &x))
			return 1;
		printf("%d %d\n", y, x);
		return 0;
	}
	test_open();
	test_every_action_is_listed();
	test_device_key();
	test_closing_keys();
	test_other_keys_keep_it_open();
	test_close_button();
	test_other_clicks_and_wheel_keep_it_open();
	test_bound_shortcuts();
	test_closed_dialog_ignores_events();
	return check_finish(
	    "help: shortcuts listed, closing keys, close button and wheel");
}
