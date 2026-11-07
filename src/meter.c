/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/meter.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RATE 48000u
#define SILENT_DB (-60.0)
#define STALL_SECONDS 5.0

typedef struct {
	pthread_t thread;
	pthread_mutex_t mutex;
	bool started;
	atomic_bool stop;
	const char *device; /* NULL: no source configured */
	mg_level level;
	double updated;
	double clip_until;
} meter_source;

struct mg_meter {
	meter_source input;
	meter_source output;
	bool demo;
	bool disabled;
	double opened;
};

static double seconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double db(double value)
{
	return value > 0 ? fmax(SILENT_DB, 20 * log10(value)) : SILENT_DB;
}

mg_level mg_measure_s16le(const unsigned char *data, size_t bytes)
{
	double peak = 0;
	double sum = 0;
	size_t count = bytes / 2;
	bool clip = false;

	for (size_t i = 0; i < count; i++) {
		unsigned int raw = (unsigned int)data[2 * i] |
				   ((unsigned int)data[2 * i + 1] << 8);
		double v =
		    (raw >= 32768 ? (int)raw - 65536 : (int)raw) / 32768.0;
		double magnitude = fabs(v);

		if (magnitude > peak)
			peak = magnitude;
		sum += v * v;
		if (magnitude >= 32760.0 / 32768)
			clip = true;
	}
	return (mg_level){db(peak), db(count ? sqrt(sum / (double)count) : 0),
			  clip, count ? 1 : 0};
}

static void publish(meter_source *s, mg_level value)
{
	pthread_mutex_lock(&s->mutex);
	s->level = value;
	s->updated = seconds();
	if (value.clipping)
		s->clip_until = s->updated + 1;
	pthread_mutex_unlock(&s->mutex);
}

static mg_level failed(int error)
{
	return (mg_level){SILENT_DB, SILENT_DB, false, error};
}

static int open_capture(snd_pcm_t **pcm, const char *device,
			unsigned int *channels)
{
	int rc =
	    snd_pcm_open(pcm, device, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);

	if (rc < 0)
		return rc;
	*channels = 2;
	rc = snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE,
				SND_PCM_ACCESS_RW_INTERLEAVED, *channels, RATE,
				1, 100000);
	if (rc < 0) {
		*channels = 1;
		rc = snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE,
					SND_PCM_ACCESS_RW_INTERLEAVED,
					*channels, RATE, 1, 100000);
	}
	if (rc >= 0)
		rc = snd_pcm_start(*pcm);
	return rc;
}

/* Reads until asked to stop; returns the error that ended it, or 0. */
static int read_loop(meter_source *s, snd_pcm_t *pcm, unsigned int channels)
{
	const struct timespec pause = {0, 5000000};
	unsigned char buffer[8192];
	double last_data = seconds();

	while (!atomic_load(&s->stop)) {
		snd_pcm_sframes_t frames;

		memset(buffer, 0, sizeof(buffer));
		frames = snd_pcm_readi(pcm, buffer,
				       sizeof(buffer) / (2 * (size_t)channels));
		if (frames == -EPIPE || frames == -ESTRPIPE) {
			int rc = snd_pcm_prepare(pcm);

			if (rc >= 0)
				rc = snd_pcm_start(pcm);
			if (rc < 0)
				return rc;
			last_data = seconds();
			continue;
		}
		if (frames > 0) {
			last_data = seconds();
			publish(s, mg_measure_s16le(buffer, (size_t)frames *
								channels * 2));
		} else if (frames < 0 && frames != -EAGAIN &&
			   frames != -EINTR) {
			return (int)frames;
		}
		if (seconds() - last_data > STALL_SECONDS)
			publish(s, failed(-ETIMEDOUT));
		nanosleep(&pause, NULL);
	}
	return 0;
}

static void *capture(void *context)
{
	meter_source *s = context;
	snd_pcm_t *pcm = NULL;
	unsigned int channels = 2;
	int rc;

	if (!s->device) {
		publish(s, failed(-ENOTSUP));
		return NULL;
	}
	rc = open_capture(&pcm, s->device, &channels);
	if (rc >= 0)
		rc = read_loop(s, pcm, channels);
	if (pcm)
		snd_pcm_close(pcm);
	if (rc < 0)
		publish(s, failed(rc));
	return NULL;
}

static int initialize(meter_source *s, const char *device)
{
	atomic_init(&s->stop, false);
	s->device = device;
	s->level = (mg_level){SILENT_DB, SILENT_DB, false, 0};
	return pthread_mutex_init(&s->mutex, NULL);
}

mg_meter *mg_meter_open(const mg_meter_config *config)
{
	mg_meter *m = calloc(1, sizeof(*m));
	meter_source *sources[2];

	if (!m)
		return NULL;
	if (initialize(&m->input, config->input_device ? config->input_device
						       : "default")) {
		free(m);
		return NULL;
	}
	if (initialize(&m->output, config->output_device)) {
		pthread_mutex_destroy(&m->input.mutex);
		free(m);
		return NULL;
	}
	m->demo = config->demo;
	m->disabled = config->disabled;
	m->opened = seconds();
	if (m->demo || m->disabled)
		return m;
	sources[0] = &m->input;
	sources[1] = &m->output;
	for (size_t i = 0; i < 2; i++) {
		int rc = pthread_create(&sources[i]->thread, NULL, capture,
					sources[i]);

		if (rc)
			sources[i]->level.status = -rc;
		else
			sources[i]->started = true;
	}
	return m;
}

void mg_meter_read(mg_meter *m, bool input, mg_level *level)
{
	meter_source *s;
	double age;

	*level = failed(-ECANCELED);
	if (!m || m->disabled)
		return;
	if (m->demo) {
		double t = seconds() - m->opened;
		double peak = -30 + 29 * sin(t * (input ? 2.2 : 3.1));

		*level = (mg_level){peak, fmax(SILENT_DB, peak - 6), false, 1};
		return;
	}
	s = input ? &m->input : &m->output;
	pthread_mutex_lock(&s->mutex);
	*level = s->level;
	age = seconds() - s->updated;
	if (level->status == 1) {
		level->peak_db =
		    fmax(SILENT_DB, level->peak_db - fmax(0, age - .05) * 30);
		if (age > .3)
			level->rms_db = SILENT_DB;
		level->clipping = seconds() < s->clip_until;
	}
	pthread_mutex_unlock(&s->mutex);
}

void mg_meter_close(mg_meter *m)
{
	if (!m)
		return;
	atomic_store(&m->input.stop, true);
	atomic_store(&m->output.stop, true);
	if (m->input.started)
		pthread_join(m->input.thread, NULL);
	if (m->output.started)
		pthread_join(m->output.thread, NULL);
	pthread_mutex_destroy(&m->input.mutex);
	pthread_mutex_destroy(&m->output.mutex);
	free(m);
}
