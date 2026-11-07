/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/engine.h"

#include <math.h>
#include <stdlib.h>

static void test_gain(void)
{
	uint32_t half = mg_gain_from_percent(50); /* -25 dB */

	CHECK(mg_gain_from_percent(100) == MG_GAIN_UNITY);
	CHECK(mg_gain_from_percent(200) == MG_GAIN_UNITY);
	CHECK(mg_gain_from_percent(0) == 0 && mg_gain_from_percent(-5) == 0);
	CHECK(labs((long)half - lround(32768 * pow(10, -25.0 / 20))) <= 1);
	for (int p = 1; p < 100; p++) {
		CHECK(mg_gain_from_percent(p) < mg_gain_from_percent(p + 1));
		CHECK(mg_gain_from_percent(p) > 0);
	}
}

static void test_mix(void)
{
	const int16_t in[8] = {1000, -1000, 2000, -2000,
			       3000, -3000, 4000, -4000};
	int16_t out[8];
	int32_t acc[8] = {0};
	bool clipped = false;

	mg_mix_add(acc, in, 4, MG_GAIN_UNITY, MG_GAIN_UNITY);
	mg_mix_finish(acc, out, 4, &clipped);
	for (int i = 0; i < 8; i++)
		CHECK(out[i] == in[i]);
	CHECK(!clipped);

	/* muted */
	for (int i = 0; i < 8; i++)
		acc[i] = 0;
	mg_mix_add(acc, in, 4, 0, 0);
	mg_mix_finish(acc, out, 4, &clipped);
	for (int i = 0; i < 8; i++)
		CHECK(out[i] == 0);
}

/* A ramp from silence to unity never overshoots and never decreases. */
static void test_ramp(void)
{
	int16_t loud[2 * 64];
	int32_t ramp[2 * 64] = {0};

	for (int i = 0; i < 2 * 64; i++)
		loud[i] = 10000;
	mg_mix_add(ramp, loud, 64, 0, MG_GAIN_UNITY);
	CHECK(ramp[0] == 0);
	CHECK(ramp[126] < 10000 && ramp[126] > 9000);
	for (size_t i = 2; i < 128; i += 2)
		CHECK(ramp[i] >= ramp[i - 2]);
}

/* Two loud streams saturate instead of wrapping. */
static void test_saturation(void)
{
	const int16_t big[4] = {30000, -30000, 30000, -30000};
	int32_t sum[4] = {0};
	int16_t result[4];
	bool clipped = false;

	mg_mix_add(sum, big, 2, MG_GAIN_UNITY, MG_GAIN_UNITY);
	mg_mix_add(sum, big, 2, MG_GAIN_UNITY, MG_GAIN_UNITY);
	mg_mix_finish(sum, result, 2, &clipped);
	CHECK(clipped);
	CHECK(result[0] == 32767 && result[1] == -32768 && result[2] == 32767);
}

/* Silence reads -60 dB, full scale 0 dB and clips; reading resets. */
static void test_levels(void)
{
	mg_levels levels = {0};
	const int16_t silence[8] = {0};
	const int16_t full[8] = {32767, 32767, -32768, -32768,
				 32767, 32767, -32768, -32768};
	mg_level_reading r;

	mg_levels_add(&levels, silence, 4, false);
	r = mg_levels_take(&levels);
	CHECK(r.rms_db == -60 && r.peak_db == -60 && !r.clipped);
	mg_levels_add(&levels, full, 4, false);
	r = mg_levels_take(&levels);
	CHECK(r.peak_db > -0.01 && r.rms_db > -0.01 && r.clipped);
	r = mg_levels_take(&levels);
	CHECK(r.peak_db == -60 && !r.clipped);
}

int main(void)
{
	test_gain();
	test_mix();
	test_ramp();
	test_saturation();
	test_levels();
	return check_finish("engine: gains, ramp, mute, saturation and levels");
}
