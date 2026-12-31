/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The controls shown by the mixer: the ALSA card, then the Bluetooth audio
 * devices, then the daemon players.
 */

#ifndef MIXER_GPD_MIXER_H
#define MIXER_GPD_MIXER_H

#include <stdbool.h>
#include <stddef.h>

typedef struct mg_mixer mg_mixer;

/* MG_APP: an application playing through the mixing daemon (one per player). */
typedef enum { MG_OUTPUT, MG_INPUT, MG_APP } mg_direction;

typedef struct {
	const char *name;
	bool volume_available;
	bool switch_available;
	int percent;
	bool muted;
	mg_direction direction;
	/* What a Bluetooth device is doing ("READY"...); NULL for the others.
	 */
	const char *status;
} mg_control;

/* Opens the card, or an in-memory demo that touches no hardware. */
int mg_open(mg_mixer **out, const char *card, bool demo);
void mg_close(mg_mixer *mixer);
size_t mg_count(const mg_mixer *mixer);
int mg_read(mg_mixer *mixer, size_t index, mg_control *control);

/* Level in percent of a raw value, rounded to the nearest. */
int mg_volume_percent(long lo, long hi, long value);

/* Raw value after a change of delta percent: at least one step, in [lo, hi]. */
long mg_volume_target(long lo, long hi, long current, int delta);

/* Changes the volume by delta percent, or toggles the mute. */
int mg_change(mg_mixer *mixer, size_t index, int delta, bool toggle);

/* Reads the daemon again and handles the ALSA events. */
int mg_refresh(mg_mixer *mixer);

/* Room for the label of an output. */
#define MG_OUTPUT_LABEL_MAX 96

/*
 * Where the daemon plays: "Auto", "Card" or the name of a Bluetooth device.
 * -ENOTCONN when the daemon is not running.
 */
int mg_output_label(const mg_mixer *mixer, char *buffer, size_t size);

/* Chooses the next output: Auto, Card, each Bluetooth device, Auto... */
int mg_output_next(mg_mixer *mixer);

/*
 * Chooses the output by name: "auto", "card", or a Bluetooth device by its
 * name (with or without "Bluetooth ") or by its address. -ENOENT for a device
 * that is not there, -ENOTCONN when the daemon is not running.
 */
int mg_output_set(mg_mixer *mixer, const char *what);

/*
 * The output of an application, an MG_APP control: "Default" (where the daemon
 * plays), "Card" or the name of a Bluetooth device, with " (on Card)" while the
 * card stands in for it. -ENOTSUP for another control, or when the daemon is
 * of a version that does not know the outputs of the applications.
 */
int mg_app_output_label(const mg_mixer *mixer, size_t index, char *buffer,
			size_t size);

/* By name: "default", "card", or a Bluetooth device as for mg_output_set. */
int mg_app_output_set(mg_mixer *mixer, size_t index, const char *what);

/* An output an application can have. */
typedef struct {
	char label[MG_OUTPUT_LABEL_MAX];
	char what[16]; /* for mg_app_output_set */
} mg_app_output;

/* The default, the card, four devices, and the one chosen when it is gone. */
#define MG_APP_OUTPUTS_MAX 7

/*
 * Fills outputs with the ones an application can have, and chosen with the
 * index of its own. Returns how many, 0 when mg_app_output_label fails.
 */
size_t mg_app_outputs(const mg_mixer *mixer, size_t index,
		      mg_app_output outputs[MG_APP_OUTPUTS_MAX],
		      size_t *chosen);

/*
 * Which microphone the daemon records: "Card" or the name of a Bluetooth
 * device. -ENOTCONN when the daemon is not running.
 */
int mg_input_label(const mg_mixer *mixer, char *buffer, size_t size);

/* Chooses the next microphone: the card, then each Bluetooth device. */
int mg_input_next(mg_mixer *mixer);

/* By name: "card", or a Bluetooth device as for mg_output_set. */
int mg_input_set(mg_mixer *mixer, const char *what);

/* Level of what the daemon plays, when it is running; false otherwise. */
bool mg_output_level(const mg_mixer *mixer, double *rms_db, double *peak_db,
		     bool *clipping);

const char *mg_error(int error);

#endif /* MIXER_GPD_MIXER_H */
