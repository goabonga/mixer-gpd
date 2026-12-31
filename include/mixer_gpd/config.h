/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* The configuration file of the interface. */

#ifndef MIXER_GPD_CONFIG_H
#define MIXER_GPD_CONFIG_H

#include <ctui/theme.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define MG_BINDING_KEYS 4

/* What a key of the interface does. */
typedef enum {
	MG_ACT_HELP,
	MG_ACT_QUIT,
	MG_ACT_OUTPUT_PAGE,
	MG_ACT_INPUT_PAGE,
	MG_ACT_SWITCH_PAGE,
	MG_ACT_UP,
	MG_ACT_DOWN,
	MG_ACT_VOLUME_UP,
	MG_ACT_VOLUME_DOWN,
	MG_ACT_MUTE,
	MG_ACT_DEVICE,	 /* where the daemon plays, or what it records */
	MG_ACT_CHECKBOX, /* the checkbox in the frame of the control */
	MG_ACT_REDRAW,
	MG_ACT_COUNT
} mg_action;

typedef struct {
	int keys[MG_BINDING_KEYS];
	size_t count;
	char label[128]; /* "F1 / ?", or "Disabled" */
} mg_binding;

typedef struct {
	mg_binding bindings[MG_ACT_COUNT];
	ctui_palette palette;
	ctui_style style;
	int foreground;
	int background;
	char path[4096]; /* the file that was read, empty for the defaults */
} mg_config;

void mg_config_default(mg_config *config);

/*
 * The defaults, overridden by $XDG_CONFIG_HOME/mixer-gpd/config.toml (or
 * ~/.config/mixer-gpd/config.toml) when it exists. False with a message in
 * error when the file cannot be read or is invalid.
 */
bool mg_config_load(mg_config *config, char *error, size_t cap);

/* The action bound to key, or MG_ACT_COUNT. */
mg_action mg_config_action(const mg_config *config, int key);

/* The key code of a shortcut name ("Ctrl+L", "F1", "PageUp", "q"), or -1. */
int mg_config_key(const char *name);

/* Installs the palette and the colours; call after initscr(). */
void mg_config_apply(mg_config *config);

/* Writes the default configuration as TOML. */
void mg_config_dump(FILE *out);

#endif /* MIXER_GPD_CONFIG_H */
