/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* The terminal interface, built on the components of ctui. */

#ifndef MIXER_GPD_UI_H
#define MIXER_GPD_UI_H

#include "mixer_gpd/config.h"
#include "mixer_gpd/meter.h"
#include "mixer_gpd/mixer.h"

/* Runs the interface, with the keys and the colours of settings, until the
 * user quits; returns the exit status. */
int mg_ui(mg_mixer *mixer, const char *card, bool demo,
	  const mg_meter_config *config, mg_config *settings);

#endif /* MIXER_GPD_UI_H */
