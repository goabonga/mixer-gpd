/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The outputs of the daemon: the sound card and the Bluetooth devices, each
 * played by a thread of its own, and which of them plays each application. An
 * application stays where it is heard until its new output is open. The
 * functions are for the thread that services the server, and never wait for
 * ALSA.
 */

#ifndef MIXER_GPD_OUTPUTS_H
#define MIXER_GPD_OUTPUTS_H

#include "mixer_gpd/bluetooth.h"
#include "mixer_gpd/server.h"

#include <stdbool.h>

typedef struct mg_outputs mg_outputs;

typedef struct {
	const char *card;      /* the PCM of the card */
	const char *bluetooth; /* the PCM automatic plays on */
	bool any_device; /* it names no device: with several, by_address does */
	const char *by_address; /* the PCM of a device: NAME:"ADDRESS" */
	unsigned int rate;
	unsigned int period; /* frames */
	int wake;	     /* an eventfd told when there is something to do */
} mg_outputs_config;

/* bt is NULL when the Bluetooth devices are not looked at. */
mg_outputs *mg_outputs_create(const mg_outputs_config *config,
			      mg_server *server, const mg_bt *bt);

/* Opens and closes the outputs, and moves the applications to them; now is in
 * seconds. */
void mg_outputs_service(mg_outputs *o, double now);

/* Asks every thread to end; true once they all have. */
bool mg_outputs_stop(mg_outputs *o);

/* To call once mg_outputs_stop() returned true. */
void mg_outputs_destroy(mg_outputs *o);

#endif /* MIXER_GPD_OUTPUTS_H */
