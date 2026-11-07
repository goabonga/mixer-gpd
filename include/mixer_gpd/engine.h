/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* Mixing of S16 stereo streams: pure functions, no I/O. */

#ifndef MIXER_GPD_ENGINE_H
#define MIXER_GPD_ENGINE_H

#include <stdbool.h>
#include <stdint.h>

#define MG_GAIN_UNITY 32768u /* Q15: 1.0 */

/* Gain of a volume in percent: -50 dB at 1 %, 0 dB at 100 %, 0 at 0. */
uint32_t mg_gain_from_percent(int percent);

/*
 * Adds frames of source to the accumulator (two int32 per frame), scaled by
 * a gain ramping linearly from gain_from to gain_to over the block, so that
 * volume changes do not click.
 */
void mg_mix_add(int32_t *accumulator, const int16_t *source, uint32_t frames,
		uint32_t gain_from, uint32_t gain_to);

/* Saturates the accumulator into destination; *clipped is set if it did. */
void mg_mix_finish(const int32_t *accumulator, int16_t *destination,
		   uint32_t frames, bool *clipped);

/* Level of what was played, accumulated block by block, read now and then. */
typedef struct {
	double sum_squares;
	uint64_t samples;
	int peak;
	bool clipped;
} mg_levels;

typedef struct {
	double rms_db;
	double peak_db;
	bool clipped;
} mg_level_reading;

void mg_levels_add(mg_levels *levels, const int16_t *frames, uint32_t count,
		   bool clipped);

/* dBFS clamped to [-60, 0] since the last take; the accumulator is reset. */
mg_level_reading mg_levels_take(mg_levels *levels);

#endif /* MIXER_GPD_ENGINE_H */
