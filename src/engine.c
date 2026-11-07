/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/engine.h"

#include <math.h>
#include <stdlib.h>

uint32_t mg_gain_from_percent(int percent)
{
	if (percent <= 0)
		return 0;
	if (percent >= 100)
		return MG_GAIN_UNITY;
	return (uint32_t)lround(
	    MG_GAIN_UNITY * pow(10.0, -50.0 * (100 - percent) / 100.0 / 20.0));
}

void mg_mix_add(int32_t *accumulator, const int16_t *source, uint32_t frames,
		uint32_t gain_from, uint32_t gain_to)
{
	for (uint32_t i = 0; i < frames; i++) {
		int64_t gain =
		    (int64_t)gain_from + ((int64_t)gain_to - gain_from) *
					     (int64_t)i / (int64_t)frames;
		size_t k = 2 * (size_t)i;

		accumulator[k] += (int32_t)(((int64_t)source[k] * gain) /
					    (int64_t)MG_GAIN_UNITY);
		accumulator[k + 1] +=
		    (int32_t)(((int64_t)source[k + 1] * gain) /
			      (int64_t)MG_GAIN_UNITY);
	}
}

void mg_mix_finish(const int32_t *accumulator, int16_t *destination,
		   uint32_t frames, bool *clipped)
{
	for (size_t i = 0; i < 2 * (size_t)frames; i++) {
		int32_t v = accumulator[i];

		if (v > 32767) {
			v = 32767;
			*clipped = true;
		} else if (v < -32768) {
			v = -32768;
			*clipped = true;
		}
		destination[i] = (int16_t)v;
	}
}

void mg_levels_add(mg_levels *levels, const int16_t *frames, uint32_t count,
		   bool clipped)
{
	for (size_t i = 0; i < 2 * (size_t)count; i++) {
		int v = abs(frames[i]);

		if (v > levels->peak)
			levels->peak = v;
		levels->sum_squares += (double)frames[i] * frames[i];
	}
	levels->samples += 2 * (uint64_t)count;
	if (clipped || levels->peak >= 32760)
		levels->clipped = true;
}

static double decibels(double ratio)
{
	return ratio > 0 ? fmax(-60, 20 * log10(ratio)) : -60;
}

mg_level_reading mg_levels_take(mg_levels *levels)
{
	double rms = 0;
	mg_level_reading reading;

	if (levels->samples)
		rms = sqrt(levels->sum_squares / (double)levels->samples) /
		      32768.0;
	reading.rms_db = decibels(rms);
	reading.peak_db = decibels(levels->peak / 32768.0);
	reading.clipped = levels->clipped;
	*levels = (mg_levels){0};
	return reading;
}
