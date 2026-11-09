/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * Messages between mixer-daemon, the ALSA plugin (players) and the mixer
 * (controller). One SOCK_SEQPACKET message is one mg_msg. A player sends PLAY
 * and gets ACCEPT with the memfd of its ring attached (SCM_RIGHTS); the
 * daemon then sends TICK each time it consumed audio. A controller sends LIST
 * and gets STATE, or SET and gets OK. OUTPUT chooses where the daemon plays.
 * An application that records sends CAPTURE and gets ACCEPT with a ring of its
 * own, which the daemon fills with the microphone; INPUT chooses which one.
 */

#ifndef MIXER_GPD_PROTO_H
#define MIXER_GPD_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define MG_PROTO_VERSION 1u
#define MG_PROTO_ID_MAX 40
#define MG_PROTO_NAME_MAX 32
#define MG_PROTO_CLIENTS_MAX 16
#define MG_PROTO_ADDR_MAX 15 /* a Bluetooth address of 14 digits, and a NUL */

/* Where the daemon plays: by itself, on the sound card, or on one Bluetooth
 * audio device. */
enum { MG_OUTPUT_AUTO, MG_OUTPUT_CARD, MG_OUTPUT_DEVICE };

/* Which microphone the daemon records: the one of the card, or the one of a
 * Bluetooth audio device. */
enum { MG_INPUT_CARD, MG_INPUT_DEVICE };

enum {
	MG_MSG_PLAY = 1,
	MG_MSG_ACCEPT,
	MG_MSG_REFUSE,
	MG_MSG_TICK,
	MG_MSG_LIST,
	MG_MSG_STATE,
	MG_MSG_SET,
	MG_MSG_OK,
	MG_MSG_OUTPUT,
	MG_MSG_CAPTURE,
	MG_MSG_INPUT
};

typedef struct {
	char id[MG_PROTO_ID_MAX];     /* generated: name-N, smallest free N */
	char name[MG_PROTO_NAME_MAX]; /* process name of the player */
	int32_t pid;
	int32_t percent;
	int32_t muted;
	float rms_db; /* of this player's own audio since the last LIST */
	float peak_db;
} mg_client_info;

typedef struct {
	uint32_t version;
	uint32_t type;
	union {
		struct {
			uint32_t frames;
		} play;
		struct {
			uint32_t frames;
			char id[MG_PROTO_ID_MAX];
		} accept;
		struct {
			int32_t error;
		} refuse;
		struct {
			uint32_t count;
			uint32_t clipped;
			int32_t output_open;
			float rms_db; /* the mix, since the last LIST */
			float peak_db;
			int32_t output_mode;		     /* MG_OUTPUT_* */
			char output_addr[MG_PROTO_ADDR_MAX]; /* of the device */
			int32_t input_mode;		     /* MG_INPUT_* */
			char input_addr[MG_PROTO_ADDR_MAX];
			mg_client_info clients[MG_PROTO_CLIENTS_MAX];
		} state;
		struct {
			char id[MG_PROTO_ID_MAX];
			int32_t percent; /* -1 leaves a value unchanged */
			int32_t muted;
		} set;
		struct {
			int32_t mode;
			char
			    addr[MG_PROTO_ADDR_MAX]; /* MG_OUTPUT_DEVICE only */
		} output;
		struct {
			int32_t mode;
			char addr[MG_PROTO_ADDR_MAX]; /* MG_INPUT_DEVICE only */
		} input;
	} u;
} mg_msg;

/* Socket path: $MIXER_SOCKET, else /run/mixer/daemon.sock, where the daemon
 * runs as a system service. */
const char *mg_proto_path(char *buffer, size_t size);

/* Listens on path (mode 0600, stale socket replaced), creating its directory.
 */
int mg_proto_listen(const char *path);
int mg_proto_connect(const char *path);

/*
 * Sends msg, with a descriptor attached when attach >= 0. Never blocks: a
 * full queue gives -EAGAIN. Returns 0 or -errno.
 */
int mg_proto_send(int fd, const mg_msg *message, int attach);

/*
 * Receives one message. Returns 0, -ECONNRESET when the peer closed, -EPROTO
 * for a wrong size or version, or -errno. *received is the attached
 * descriptor or -1 (may be NULL: an attached descriptor is then closed).
 */
int mg_proto_recv(int fd, mg_msg *message, int *received);

/* Process and user of the peer of a connected socket. */
int mg_proto_peer(int fd, int *pid, unsigned int *uid);

#endif /* MIXER_GPD_PROTO_H */
