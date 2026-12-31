/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The microphone of the daemon: the one of the card, or the one of the
 * Bluetooth device a controller chose, recorded in a thread of its own while
 * an application records. The functions are for the thread that services the
 * server, and never wait for ALSA.
 */

#ifndef MIXER_GPD_MICROPHONE_H
#define MIXER_GPD_MICROPHONE_H

#include "mixer_gpd/bluetooth.h"
#include "mixer_gpd/server.h"

#include <stdbool.h>

typedef struct mg_microphone mg_microphone;

typedef struct {
	const char *card;	/* the PCM of the card */
	const char *by_address; /* the PCM of a device: NAME:"ADDRESS" */
	unsigned int rate;
	unsigned int period; /* frames */
	int wake;	     /* an eventfd told when there is something to do */
} mg_microphone_config;

/* bt is NULL when the Bluetooth devices are not looked at. */
mg_microphone *mg_microphone_create(const mg_microphone_config *config,
				    mg_server *server, const mg_bt *bt);

/* Opens, switches and closes the microphone; now is in seconds. */
void mg_microphone_service(mg_microphone *m, double now);

/* Asks every thread to end; true once they all have. */
bool mg_microphone_stop(mg_microphone *m);

/* To call once mg_microphone_stop() returned true. */
void mg_microphone_destroy(mg_microphone *m);

#endif /* MIXER_GPD_MICROPHONE_H */
