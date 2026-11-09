/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The mixing daemon without its sound card: it accepts players (the ALSA
 * plugin) and controllers (the mixer) on a listening socket, gives each
 * player an id name-N, and mixes their rings one period at a time. The caller
 * drives it: mg_server_service() between periods, mg_server_mix() for each
 * period to play.
 */

#ifndef MIXER_GPD_SERVER_H
#define MIXER_GPD_SERVER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct mg_server mg_server;

/* Takes ownership of listen_fd. */
mg_server *mg_server_create(int listen_fd);
void mg_server_destroy(mg_server *server);

/* Handles pending connections and messages without blocking. */
void mg_server_service(mg_server *server);

/*
 * Mixes frames of every running player into out (S16 stereo); players are
 * told by a TICK that audio was consumed.
 */
void mg_server_mix(mg_server *server, int16_t *out, uint32_t frames);

/* Players that started and have not stopped. */
unsigned int mg_server_running(const mg_server *server);

/*
 * What a controller asked: an MG_OUTPUT_* mode and, for MG_OUTPUT_DEVICE, the
 * address of the device (MG_PROTO_ADDR_MAX bytes). The server only keeps and
 * reports it; the caller plays accordingly. Starts as MG_OUTPUT_AUTO.
 */
int mg_server_output(const mg_server *server, char *address);

/* Reported to controllers: whether the daemon holds the sound card. */
void mg_server_set_output_open(mg_server *server, bool open);

/*
 * Descriptors to wait on: the listening socket and every client. Fills fds
 * (at most max) and returns how many.
 */
unsigned int mg_server_descriptors(const mg_server *server, int *fds,
				   unsigned int max);

#endif /* MIXER_GPD_SERVER_H */
