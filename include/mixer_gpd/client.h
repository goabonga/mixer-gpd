/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The mixer's side of the daemon socket: lists the players and sets their
 * volume and mute. It connects when needed (which starts mixer-daemon under
 * socket activation), never waits long, and retries at most once a second.
 */

#ifndef MIXER_GPD_CLIENT_H
#define MIXER_GPD_CLIENT_H

#include "mixer_gpd/proto.h"

#include <stdbool.h>

typedef struct mg_client mg_client;

typedef struct {
	unsigned int count;
	mg_client_info clients[MG_PROTO_CLIENTS_MAX];
	bool output_open;
	bool clipped;
	double rms_db; /* the mix since the previous call */
	double peak_db;
} mg_daemon_state;

/* path NULL is the default socket. Does not connect. */
mg_client *mg_client_create(const char *path);
void mg_client_destroy(mg_client *client);

/* Asks the daemon for its state. 0, or -ENOTCONN / -ETIMEDOUT / -errno. */
int mg_client_state(mg_client *client, mg_daemon_state *state);

/*
 * A percent or muted below 0 leaves that value unchanged. 0, or -ENOENT when
 * the player is gone, or the errors above.
 */
int mg_client_set(mg_client *client, const char *id, int percent, int muted);

#endif /* MIXER_GPD_CLIENT_H */
