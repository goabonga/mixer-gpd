/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* DAC routes are raw boolean controls, independent of the simple switches. */

#ifndef MIXER_GPD_ROUTE_SWITCH_H
#define MIXER_GPD_ROUTE_SWITCH_H

#include <alsa/asoundlib.h>
#include <stdbool.h>

/* Muted when no present route is on; -ENOENT when none is present. */
int mg_routes_read(snd_hctl_elem_t *const routes[2], bool *muted);
int mg_routes_set(snd_hctl_elem_t *const routes[2], bool muted);

#endif /* MIXER_GPD_ROUTE_SWITCH_H */
