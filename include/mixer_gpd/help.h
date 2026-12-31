/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* The keyboard shortcuts dialog of the interface. */

#ifndef MIXER_GPD_HELP_H
#define MIXER_GPD_HELP_H

#include "mixer_gpd/config.h"

#include <ctui/helpview.h>
#include <ncurses.h>
#include <stdbool.h>

typedef struct {
	ctui_helpview view;
	bool open;
} mg_help;

/* Lists the shortcuts of config from now on (NULL: the defaults); config
 * must outlive the dialog. */
void mg_help_bind(const mg_config *config);

/* Opens the dialog, scrolled to the top. */
void mg_help_open(mg_help *help);

/* Feeds a key to the open dialog: the help shortcuts, Esc, Enter, q, ? and
 * Ctrl-C close it, the others scroll it. */
void mg_help_key(mg_help *help, int key, int lines, int cols);

/* Feeds a mouse event at screen cell (y, x): a left press on the close
 * button closes the dialog, the wheel scrolls it. */
void mg_help_mouse(mg_help *help, int y, int x, mmask_t bstate, int lines,
		   int cols);

void mg_help_draw(const mg_help *help);

#endif /* MIXER_GPD_HELP_H */
