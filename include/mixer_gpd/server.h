/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The mixing daemon without its sound card: it accepts players (the ALSA
 * plugin) and controllers (the mixer) on a listening socket, gives each
 * player an id name-N, and mixes their rings one period at a time. The caller
 * drives it: mg_server_service() often enough to answer them, mg_server_mix()
 * for each period to play.
 *
 * One thread creates, services, questions and destroys the server. The threads
 * of the PCMs only call mg_server_mix() and mg_server_capture_feed(), which
 * hold its lock for the time of one period of samples: nothing blocks under it.
 */

#ifndef MIXER_GPD_SERVER_H
#define MIXER_GPD_SERVER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct mg_server mg_server;

/* Takes ownership of listen_fd. */
mg_server *mg_server_create(int listen_fd);
void mg_server_destroy(mg_server *server);

/*
 * The choices of the controllers in a file: the output, the microphone, and the
 * volume, mute and output of the applications. Loading comes before the first
 * service; no file is not an error, and a line that means nothing is skipped.
 * Saving replaces the file whole. Both return 0 or -errno, -EINVAL for a file
 * that is something else.
 */
int mg_server_load(mg_server *server, const char *path);
int mg_server_save(mg_server *server, const char *path);

/* Whether a choice changed since the last save, even one that failed. */
bool mg_server_unsaved(const mg_server *server);

/* Handles pending connections and messages without blocking. */
void mg_server_service(mg_server *server);

/* Outputs are numbered from 0, where every player starts: a caller that does
 * not mix 0 lets them wait there until it attaches them to an output. */
#define MG_SERVER_OUTPUTS 16

typedef struct {
	const char *id;
	const char *address; /* of the device, for MG_OUTPUT_DEVICE */
	int mode; /* what a controller chose for it: MG_OUTPUT_DEFAULT... */
	unsigned int slot; /* designates it, until the next service */
	unsigned int output;
	bool running; /* started, and has not stopped */
} mg_server_player;

/* Fills players (at most max) and returns how many. */
unsigned int mg_server_players(const mg_server *server,
			       mg_server_player *players, unsigned int max);

/* From now on, output mixes the player of a slot. */
void mg_server_attach(mg_server *server, unsigned int slot,
		      unsigned int output);
unsigned int mg_server_player_output(const mg_server *server,
				     unsigned int slot);

/* Reported to controllers: the place where a player is to be heard, as an
 * MG_OUTPUT_* mode and, for MG_OUTPUT_DEVICE, an address. */
void mg_server_note_place(mg_server *server, unsigned int slot, int mode,
			  const char *address);

/* Every player of an output goes back to 0. */
void mg_server_detach(mg_server *server, unsigned int output);

/*
 * Mixes frames of every running player of an output into out (S16 stereo);
 * players are told by a TICK that audio was consumed.
 */
void mg_server_mix(mg_server *server, unsigned int output, int16_t *out,
		   uint32_t frames);

/* Players that started and have not stopped. */
unsigned int mg_server_running(const mg_server *server);

/*
 * What a controller asked: an MG_OUTPUT_* mode and, for MG_OUTPUT_DEVICE, the
 * address of the device (MG_PROTO_ADDR_MAX bytes). The server only keeps and
 * reports it; the caller plays accordingly. Starts as MG_OUTPUT_AUTO.
 */
int mg_server_output(const mg_server *server, char *address);

/*
 * The microphone a controller asked for: an MG_INPUT_* mode and, for
 * MG_INPUT_DEVICE, the address of the device (MG_PROTO_ADDR_MAX bytes). Kept
 * and reported like the output. Starts as MG_INPUT_CARD.
 */
int mg_server_input(const mg_server *server, char *address);

/* Applications recording that started their stream and have not stopped. */
unsigned int mg_server_capturing(const mg_server *server);

/*
 * Gives frames (S16 stereo) of the microphone to every recording application
 * that started; one whose ring is full loses what does not fit. Each is told
 * by a TICK.
 */
void mg_server_capture_feed(mg_server *server, const int16_t *frames,
			    uint32_t count);

/* Reported to controllers: whether the daemon holds an output open. */
void mg_server_set_output_open(mg_server *server, bool open);

/*
 * Descriptors to wait on: the listening socket and every client. Fills fds
 * (at most max) and returns how many.
 */
unsigned int mg_server_descriptors(const mg_server *server, int *fds,
				   unsigned int max);

#endif /* MIXER_GPD_SERVER_H */
