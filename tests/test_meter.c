/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/meter.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <unistd.h>

static atomic_int starts;
static atomic_int injected;

/* ld --wrap requires the reserved __wrap_ and __real_ prefixes. */
/* NOLINTBEGIN(bugprone-reserved-identifier) */
int __real_snd_pcm_start(snd_pcm_t *pcm);
snd_pcm_sframes_t __real_snd_pcm_readi(snd_pcm_t *pcm, void *buffer,
				       snd_pcm_uframes_t frames);

int __wrap_snd_pcm_start(snd_pcm_t *pcm)
{
	atomic_fetch_add(&starts, 1);
	return __real_snd_pcm_start(pcm);
}

/* The first read reports an overrun, which the capture must survive. */
snd_pcm_sframes_t __wrap_snd_pcm_readi(snd_pcm_t *pcm, void *buffer,
				       snd_pcm_uframes_t frames)
{
	if (!atomic_exchange(&injected, 1))
		return -EPIPE;
	return __real_snd_pcm_readi(pcm, buffer, frames);
}
/* NOLINTEND(bugprone-reserved-identifier) */

static void test_measure(void)
{
	const unsigned char silence[] = {0, 0, 0, 0};
	const unsigned char half[] = {0, 64, 0, 192}; /* +0.5, -0.5 */
	const unsigned char full[] = {0, 128, 255, 127};
	mg_level level = mg_measure_s16le(silence, sizeof(silence));

	CHECK(level.peak_db == -60 && level.rms_db == -60 && !level.clipping);
	level = mg_measure_s16le(half, sizeof(half));
	CHECK(fabs(level.peak_db + 6.0206) < .001);
	CHECK(fabs(level.rms_db + 6.0206) < .001 && !level.clipping);
	level = mg_measure_s16le(full, sizeof(full));
	CHECK(level.peak_db == 0 && level.rms_db > -.001 && level.clipping);
	level = mg_measure_s16le(silence, 1);
	CHECK(level.status == 0);
}

static mg_level wait_measured(mg_meter *m, bool input)
{
	mg_level level = {0};

	for (int i = 0; i < 100; i++) {
		mg_meter_read(m, input, &level);
		if (level.status == 1)
			break;
		usleep(10000);
	}
	return level;
}

int main(void)
{
	mg_meter_config config = {.disabled = true};
	mg_meter *m = mg_meter_open(&config);
	mg_level level;

	test_measure();
	CHECK(m != NULL);
	mg_meter_read(m, true, &level);
	CHECK(level.status == -ECANCELED);
	mg_meter_close(m);

	/* two ALSA captures on the null PCM: silence, measured */
	config =
	    (mg_meter_config){.input_device = "null", .output_device = "null"};
	m = mg_meter_open(&config);
	CHECK(m != NULL);
	level = wait_measured(m, true);
	CHECK(level.status == 1 && level.rms_db == -60);
	level = wait_measured(m, false);
	CHECK(level.status == 1);
	mg_meter_close(m);
	/* both captures start, and the overrun restarts one */
	CHECK(atomic_load(&starts) >= 3);

	/* no output monitor configured: the output is unavailable */
	config = (mg_meter_config){.input_device = "null"};
	m = mg_meter_open(&config);
	CHECK(m != NULL);
	for (int i = 0; i < 100; i++) {
		mg_meter_read(m, false, &level);
		if (level.status < 0)
			break;
		usleep(10000);
	}
	CHECK(level.status == -ENOTSUP);
	mg_meter_close(m);
	return check_finish(
	    "meter: rms, peak, clipping, silence, disabled, ALSA capture");
}
