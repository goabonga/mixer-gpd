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
	int output_mode; /* MG_OUTPUT_*: what the daemon was asked to play on */
	char
	    output_addr[MG_PROTO_ADDR_MAX]; /* the device of MG_OUTPUT_DEVICE */
	int input_mode; /* MG_INPUT_*: the microphone the daemon records */
	char input_addr[MG_PROTO_ADDR_MAX]; /* the device of MG_INPUT_DEVICE */
	double rms_db; /* the mix since the previous call */
	double peak_db;
	/* The output of each of the clients, in the same order. Not known with
	 * a daemon of an older version. */
	bool routes_known;
	mg_route_info routes[MG_PROTO_CLIENTS_MAX];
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

/*
 * Tells the daemon where to play: an MG_OUTPUT_* mode and, for
 * MG_OUTPUT_DEVICE, the 14 hexadecimal digits of a Bluetooth address (NULL
 * otherwise). 0, -EINVAL when the daemon refuses it, or the errors above.
 */
int mg_client_set_output(mg_client *client, int mode, const char *address);

/*
 * The output of one player: MG_OUTPUT_DEFAULT (where the daemon plays), CARD or
 * DEVICE and its address. 0, -ENOENT when the player is gone, or the errors
 * above.
 */
int mg_client_set_app_output(mg_client *client, const char *id, int mode,
			     const char *address);

/* The same for the microphone: an MG_INPUT_* mode and a device address. */
int mg_client_set_input(mg_client *client, int mode, const char *address);

#endif /* MIXER_GPD_CLIENT_H */
