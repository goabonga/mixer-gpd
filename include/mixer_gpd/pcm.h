/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * An ALSA PCM in a thread of its own, which opens it, records it one period at
 * a time and closes it. Whatever the PCM does (it can take seconds to open),
 * only its thread waits: the functions below never block, except mg_pcm_free()
 * on a thread that has not ended.
 */

#ifndef MIXER_GPD_PCM_H
#define MIXER_GPD_PCM_H

#include <stdbool.h>
#include <stdint.h>

typedef struct mg_pcm mg_pcm;

typedef enum {
	MG_PCM_OPENING,
	MG_PCM_RUNNING,
	MG_PCM_ENDED /* closed: stopped, or failed */
} mg_pcm_state;

/*
 * Takes the frames recorded (S16 stereo). Called by the thread of the PCM.
 */
typedef void (*mg_pcm_exchange)(void *context, int16_t *block, uint32_t frames);

typedef struct {
	const char *device; /* copied */
	unsigned int rate;
	unsigned int period; /* frames */
	int wake; /* an eventfd told of each change of state, or -1 */
	mg_pcm_exchange exchange;
	void *context;
} mg_pcm_config;

/* Starts the thread, which opens the PCM. NULL when it cannot start. */
mg_pcm *mg_pcm_start(const mg_pcm_config *config);

mg_pcm_state mg_pcm_status(const mg_pcm *pcm);

/* Once ended: why (an ALSA error), or 0 when it was stopped. */
int mg_pcm_error(const mg_pcm *pcm);

/* Whether the PCM could be opened. */
bool mg_pcm_opened(const mg_pcm *pcm);

/* Asks the thread to close the PCM and to end, without waiting for it. The
 * exchange function is not called again, but for a call already begun. */
void mg_pcm_stop(mg_pcm *pcm);

/* Waits for the thread, which has to be stopped, and frees everything. */
void mg_pcm_free(mg_pcm *pcm);

#endif /* MIXER_GPD_PCM_H */
