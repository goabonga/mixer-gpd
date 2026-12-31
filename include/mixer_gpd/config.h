/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* The configuration file of the interface. */

#ifndef MIXER_GPD_CONFIG_H
#define MIXER_GPD_CONFIG_H

#include <ctui/theme.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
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

/* Installs the palette and the colours; call after initscr(). */
void mg_config_apply(mg_config *config);

/* Writes the default configuration as TOML. */
void mg_config_dump(FILE *out);

#endif /* MIXER_GPD_CONFIG_H */
