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
#define WAIT_MS 100
#define STALL_MS 2000 /* without taking audio, a PCM has failed */
#define STUCK_MS 3000
#define FINISH_MS 200 /* to play what was taken, once stopped */
#define AHEAD_MS 1000 /* what a PCM takes at once, at most, in a second */

struct mg_pcm {
	mg_pcm_config config;
	char device[DEVICE_MAX];
	pthread_t thread;
	int16_t *block;
	atomic_int state;
	atomic_bool stopping;
	_Atomic uint64_t progress; /* when it last did something, in ms */
	uint64_t pace_since;	   /* of the thread: see pace() */
	uint64_t paced;
	/* written by the thread before the state that tells they are there */
	int error;
	bool opened;
};

static uint64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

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
	int rc = snd_pcm_open(pcm, p->device,
			      p->config.capture ? SND_PCM_STREAM_CAPTURE
						: SND_PCM_STREAM_PLAYBACK,
			      SND_PCM_NONBLOCK);

	if (rc >= 0)
		rc = snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE,
					SND_PCM_ACCESS_RW_INTERLEAVED, 2,
					p->config.rate, 1, LATENCY_US);
	if (rc >= 0 && p->config.capture)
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

/*
 * A PCM that takes everything at once (the null one) must not keep a processor
 * busy, nor drain the applications much faster than they play. Counted over
 * one second at a time, so that the clock of a sound card may differ from ours.
 */
static void pace(mg_pcm *p)
{
	uint64_t now = now_ms();

	p->paced += p->config.period;
	if (now - p->pace_since >= 1000u) {
		p->pace_since = now;
		p->paced = 0;
	} else if (p->paced * 1000u / p->config.rate >
		   now - p->pace_since + AHEAD_MS) {
		nap_us(1000000ull * p->config.period / p->config.rate);
	}
}

/* Whether to drop what is left to play: it was stopped, and nothing moves. */
static bool given_up(const mg_pcm *p)
{
	return atomic_load(&p->stopping) &&
	       now_ms() - atomic_load(&p->progress) > FINISH_MS;
}

/* Lets the PCM play what the applications gave it, for a moment. */
static void finish(snd_pcm_t *pcm)
{
	snd_pcm_sframes_t delay = 0;

	for (int waited = 0; waited < FINISH_MS; waited += 5) {
		if (snd_pcm_state(pcm) != SND_PCM_STATE_RUNNING ||
		    snd_pcm_delay(pcm, &delay) < 0 || delay <= 0)
			return;
		nap_us(5000);
	}
}

/* Plays one period. It waits for the PCM a little at a time, to notice that it
 * has to stop, or that the PCM takes nothing any more. */
static int play(mg_pcm *p, snd_pcm_t *pcm)
{
	unsigned int period = p->config.period;
	unsigned int done = 0;
	bool waited = false;

	p->config.exchange(p->config.context, p->block, period);
	while (done < period && !given_up(p)) {
		snd_pcm_sframes_t n = snd_pcm_writei(
		    pcm, p->block + 2 * (size_t)done, period - done);

		if (n > 0) {
			done += (unsigned int)n;
			waited = false;
			atomic_store(&p->progress, now_ms());
			continue;
		}
		if (now_ms() - atomic_load(&p->progress) > STALL_MS)
			return -EIO;
		if (n == 0 || n == -EAGAIN) {
			/* the descriptor of some plugins is always ready */
			if (waited)
				nap_us(1000);
			n = snd_pcm_wait(pcm, WAIT_MS);
			waited = true;
		}
		if (n < 0 && n != -EINTR)
			n = snd_pcm_recover(pcm, (int)n, 1);
		if (n < 0 && n != -EINTR && n != -EAGAIN)
			return (int)n;
	}
	pace(p);
	return 0;
}

/* Plays nowhere: the applications go on at the real rate. */
static void play_nowhere(mg_pcm *p)
{
	uint64_t period_ns = 1000000000ull * p->config.period / p->config.rate;
	struct timespec next;

	clock_gettime(CLOCK_MONOTONIC, &next);
	while (!atomic_load(&p->stopping)) {
		p->config.exchange(p->config.context, p->block,
				   p->config.period);
		next.tv_nsec += (long)period_ns;
		if (next.tv_nsec >= 1000000000L) {
			next.tv_nsec -= 1000000000L;
			next.tv_sec++;
		}
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
	}
}

static void *serve(void *context)
{
	mg_pcm *p = context;
	snd_pcm_t *pcm = NULL;
	int rc;

	if (!p->config.device) {
		enter(p, MG_PCM_RUNNING);
		play_nowhere(p);
		enter(p, MG_PCM_ENDED);
		return NULL;
	}
	rc = open_pcm(p, &pcm);
	if (rc >= 0) {
		p->opened = true;
		atomic_store(&p->progress, now_ms());
		p->pace_since = now_ms();
		enter(p, MG_PCM_RUNNING);
		while (rc >= 0 && !atomic_load(&p->stopping))
			rc = p->config.capture ? record(p, pcm) : play(p, pcm);
		if (rc >= 0 && !p->config.capture)
			finish(pcm);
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
	if (config->device) {
		snprintf(p->device, sizeof(p->device), "%s", config->device);
		p->config.device = p->device;
	}
	atomic_init(&p->state, MG_PCM_OPENING);
	atomic_init(&p->progress, now_ms());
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

bool mg_pcm_stuck(const mg_pcm *p)
{
	return p->config.device && !p->config.capture &&
	       mg_pcm_status(p) != MG_PCM_ENDED &&
	       now_ms() - atomic_load(&p->progress) > STUCK_MS;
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
