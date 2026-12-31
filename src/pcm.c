/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/pcm.h"

#include <alsa/asoundlib.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <time.h>

#define LATENCY_US 60000
#define DEVICE_MAX 96
#define CAPTURE_READS 8 /* periods read at once, at most */

struct mg_pcm {
	mg_pcm_config config;
	char device[DEVICE_MAX];
	pthread_t thread;
	int16_t *block;
	atomic_int state;
	atomic_bool stopping;
	/* written by the thread before the state that tells they are there */
	int error;
	bool opened;
};

static void nap_us(uint64_t us)
{
	struct timespec t = {(time_t)(us / 1000000u),
			     (long)(us % 1000000u) * 1000L};

	nanosleep(&t, NULL);
}

static void enter(mg_pcm *p, mg_pcm_state state)
{
	int wake = p->config.wake;

	/* nothing of p is touched after this: once ended it may be freed */
	atomic_store(&p->state, state);
	if (wake >= 0)
		eventfd_write(wake, 1);
}

static int open_pcm(const mg_pcm *p, snd_pcm_t **pcm)
{
	int rc = snd_pcm_open(pcm, p->device, SND_PCM_STREAM_CAPTURE,
			      SND_PCM_NONBLOCK);

	if (rc >= 0)
		rc = snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE,
					SND_PCM_ACCESS_RW_INTERLEAVED, 2,
					p->config.rate, 1, LATENCY_US);
	if (rc >= 0)
		rc = snd_pcm_start(*pcm);
	if (rc < 0 && *pcm) {
		snd_pcm_close(*pcm);
		*pcm = NULL;
	}
	return rc;
}

/* Gives what was recorded, a few periods at most, until nothing is left. */
static int record(mg_pcm *p, snd_pcm_t *pcm)
{
	for (int reads = 0; reads < CAPTURE_READS; reads++) {
		snd_pcm_sframes_t got =
		    snd_pcm_readi(pcm, p->block, p->config.period);

		if (got == -EAGAIN)
			break;
		if (got < 0)
			got = snd_pcm_recover(pcm, (int)got, 1);
		if (got < 0)
			return (int)got;
		if (atomic_load(&p->stopping))
			break;
		if (got > 0)
			p->config.exchange(p->config.context, p->block,
					   (uint32_t)got);
	}
	nap_us(1000000ull * p->config.period / p->config.rate);
	return 0;
}

static void *serve(void *context)
{
	mg_pcm *p = context;
	snd_pcm_t *pcm = NULL;
	int rc = open_pcm(p, &pcm);

	if (rc >= 0) {
		p->opened = true;
		enter(p, MG_PCM_RUNNING);
		while (rc >= 0 && !atomic_load(&p->stopping))
			rc = record(p, pcm);
		snd_pcm_drop(pcm);
		snd_pcm_close(pcm);
	}
	p->error = rc < 0 ? rc : 0;
	enter(p, MG_PCM_ENDED);
	return NULL;
}

mg_pcm *mg_pcm_start(const mg_pcm_config *config)
{
	mg_pcm *p = calloc(1, sizeof(*p));
	sigset_t all;
	sigset_t before;
	int rc;

	if (!p)
		return NULL;
	p->block = calloc(2 * (size_t)config->period, sizeof(*p->block));
	if (!p->block) {
		free(p);
		return NULL;
	}
	p->config = *config;
	snprintf(p->device, sizeof(p->device), "%s", config->device);
	p->config.device = p->device;
	atomic_init(&p->state, MG_PCM_OPENING);
	atomic_init(&p->stopping, false);
	/* the signals are for the thread that waits for them */
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &before);
	rc = pthread_create(&p->thread, NULL, serve, p);
	pthread_sigmask(SIG_SETMASK, &before, NULL);
	if (rc != 0) {
		free(p->block);
		free(p);
		return NULL;
	}
	return p;
}

mg_pcm_state mg_pcm_status(const mg_pcm *p)
{
	return (mg_pcm_state)atomic_load(&p->state);
}

int mg_pcm_error(const mg_pcm *p)
{
	return p->error;
}

bool mg_pcm_opened(const mg_pcm *p)
{
	return p->opened;
}

void mg_pcm_stop(mg_pcm *p)
{
	atomic_store(&p->stopping, true);
}

void mg_pcm_free(mg_pcm *p)
{
	if (!p)
		return;
	pthread_join(p->thread, NULL);
	free(p->block);
	free(p);
}
