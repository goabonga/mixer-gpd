/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/help.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const mg_config *bound;
static mg_config defaults;
static ctui_help_entry general[4];
static ctui_help_entry pages[4];
static ctui_help_entry controls[7];
static const ctui_help_group groups[] = {
    {"General", general, COUNT(general)},
    {"Pages", pages, COUNT(pages)},
    {"Controls", controls, COUNT(controls)},
};

/* The bound configuration, or the defaults. */
static const mg_config *config(void)
{
	if (bound)
		return bound;
	if (!defaults.bindings[MG_ACT_QUIT].count)
		mg_config_default(&defaults);
	return &defaults;
}

/* The keys of an action and what it does. */
static ctui_help_entry entry(mg_action action, const char *description)
{
	return (ctui_help_entry){config()->bindings[action].label, description};
}

void mg_help_bind(const mg_config *c)
{
	bound = c;
}

void mg_help_open(mg_help *help)
{
	general[0] = entry(MG_ACT_HELP, "Show the shortcuts");
	general[1] = (ctui_help_entry){"Esc", "Close the shortcuts"};
	general[2] = entry(MG_ACT_REDRAW, "Redraw");
	general[3] = entry(MG_ACT_QUIT, "Quit");
	pages[0] = entry(MG_ACT_OUTPUT_PAGE, "Output page");
	pages[1] = entry(MG_ACT_INPUT_PAGE, "Input page");
	pages[2] = entry(MG_ACT_SWITCH_PAGE, "Switch pages");
	pages[3] = entry(MG_ACT_DEVICE, "Output or microphone");
	controls[0] = entry(MG_ACT_UP, "Previous control");
	controls[1] = entry(MG_ACT_DOWN, "Next control");
	controls[2] = entry(MG_ACT_VOLUME_UP, "Volume up 5 %");
	controls[3] = entry(MG_ACT_VOLUME_DOWN, "Volume down 5 %");
	controls[4] = entry(MG_ACT_MUTE, "Mute or unmute");
	controls[5] = entry(MG_ACT_CHECKBOX, "Ext Spk checkbox");
	controls[6] = entry(MG_ACT_DEVICE, "Application output");
	ctui_helpview_init(&help->view, groups, COUNT(groups));
	help->view.title = "Keyboard shortcuts";
	help->open = true;
}

void mg_help_key(mg_help *help, int key, int lines, int cols)
{
	if (!help->open || key == ERR)
		return;
	if (mg_config_action(config(), key) == MG_ACT_HELP ||
	    ctui_helpview_key(&help->view, key, lines, cols) !=
		CTUI_DIALOG_OPEN)
		help->open = false;
}

void mg_help_mouse(mg_help *help, int y, int x, mmask_t bstate, int lines,
		   int cols)
{
	if (!help->open)
		return;
	if (bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)) {
		if (ctui_helpview_click(&help->view, lines, cols, y, x) !=
		    CTUI_DIALOG_OPEN)
			help->open = false;
	} else if (bstate & BUTTON4_PRESSED) {
		ctui_helpview_wheel(&help->view, lines, cols, -1);
	} else if (bstate & BUTTON5_PRESSED) {
		ctui_helpview_wheel(&help->view, lines, cols, 1);
	}
}

void mg_help_draw(const mg_help *help)
{
	if (help->open)
		ctui_helpview_draw(&help->view);
}
