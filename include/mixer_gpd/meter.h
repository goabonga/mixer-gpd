/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* Live signal levels of the input and the output, measured in threads. */

#ifndef MIXER_GPD_METER_H
#define MIXER_GPD_METER_H

#include <stdbool.h>
#include <stddef.h>

typedef struct mg_meter mg_meter;

typedef struct {
	const char *input_device;  /* ALSA capture PCM (default: "default") */
	const char *output_device; /* ALSA capture PCM monitoring the output */
	bool demo;
	bool disabled;
} mg_meter_config;

/* status: 1 measured, 0 waiting, negative error; dBFS clamped to [-60, 0]. */
typedef struct {
	double peak_db;
	double rms_db;
	bool clipping;
	int status;
} mg_level;

/* Level of little-endian signed 16-bit samples. */
mg_level mg_measure_s16le(const unsigned char *data, size_t bytes);

mg_meter *mg_meter_open(const mg_meter_config *config);
void mg_meter_read(mg_meter *meter, bool input, mg_level *level);
void mg_meter_close(mg_meter *meter);

#endif /* MIXER_GPD_METER_H */
