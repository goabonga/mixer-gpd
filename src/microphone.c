/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/microphone.h"

#include "mixer_gpd/pcm.h"
#include "mixer_gpd/proto.h"

#include <alsa/asoundlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IDLE_CLOSE_SECONDS 2
#define RETRY_SECONDS 1
#define BLUETOOTH_BACKOFF_SECONDS 5
#define PCM_NAME_MAX 96
#define LINES_MAX 4 /* the microphone, and the ones that are closing */

typedef struct {
	mg_pcm *pcm; /* NULL: free */
	char name[PCM_NAME_MAX];
	bool on_bluetooth;
	bool leaving;
} line;

struct mg_microphone {
	mg_microphone_config config;
	mg_server *server;
	const mg_bt *bt;
	line lines[LINES_MAX];
	char announced[PCM_NAME_MAX];
	char device[PCM_NAME_MAX]; /* the PCM of the device chosen */
	double idle_since;
	double retry_at;
	bool failed; /* the Bluetooth microphone could not be opened */
	double failed_at;
};

mg_microphone *mg_microphone_create(const mg_microphone_config *config,
				    mg_server *server, const mg_bt *bt)
{
	mg_microphone *m = calloc(1, sizeof(*m));

	if (!m)
		return NULL;
	m->config = *config;
	m->server = server;
	m->bt = bt;
	return m;
}

/* The thread of the microphone gives what it heard to the applications. */
static void feed(void *context, int16_t *block, uint32_t frames)
{
	const mg_microphone *m = context;

	mg_server_capture_feed(m->server, block, frames);
}

/*
 * The PCM to record from: the card, or the device a controller chose while it
 * is there and its microphone did not just fail to open.
 */
static const char *wanted(mg_microphone *m, double now, bool *bluetooth)
{
	char address[MG_PROTO_ADDR_MAX];
	char text[MG_BT_ADDR_TEXT];
	int mode = mg_server_input(m->server, address);
	const mg_bt_device *device;

	*bluetooth = false;
	if (mode != MG_INPUT_DEVICE || !m->bt ||
	    (m->failed && now - m->failed_at <= BLUETOOTH_BACKOFF_SECONDS))
		return m->config.card;
	device = mg_bt_find(m->bt, address);
	if (!device || device->state == MG_BT_CONNECTING ||
	    !mg_bt_address_text(address, text, sizeof(text)))
		return m->config.card;
	snprintf(m->device, sizeof(m->device), "%s:\"%s\"",
		 m->config.by_address, text);
	*bluetooth = true;
	return m->device;
}

static void leave(line *l)
{
	l->leaving = true;
	mg_pcm_stop(l->pcm);
}

/* The thread of a line ended by itself: the PCM failed. */
static void note_failure(mg_microphone *m, const line *l, double now)
{
	const char *why = snd_strerror(mg_pcm_error(l->pcm));

	if (mg_pcm_opened(l->pcm))
		fprintf(stderr, "Input failed: %s\n", why);
	else
		fprintf(stderr, "Cannot open %s: %s\n", l->name, why);
	if (l->on_bluetooth) {
		/* the microphone of the card takes over */
		m->failed = true;
		m->failed_at = now;
	} else {
		m->retry_at = now + RETRY_SECONDS;
	}
}

/* Frees the lines whose thread ended, and announces the one that opened. */
static void look_at_lines(mg_microphone *m, double now)
{
	for (int i = 0; i < LINES_MAX; i++) {
		line *l = &m->lines[i];
		mg_pcm_state state;

		if (!l->pcm)
			continue;
		state = mg_pcm_status(l->pcm);
		if (state == MG_PCM_RUNNING && !l->leaving &&
		    strcmp(m->announced, l->name) != 0) {
			fprintf(stderr, "Input: %s\n", l->name);
			snprintf(m->announced, sizeof(m->announced), "%s",
				 l->name);
		}
		if (state != MG_PCM_ENDED)
			continue;
		if (!l->leaving)
			note_failure(m, l, now);
		mg_pcm_free(l->pcm);
		*l = (line){0};
	}
}

static void open_line(mg_microphone *m, const char *name, bool bluetooth,
		      double now)
{
	mg_pcm_config config = {.device = name,
				.capture = true,
				.rate = m->config.rate,
				.period = m->config.period,
				.wake = m->config.wake,
				.exchange = feed,
				.context = m};
	line *slot = NULL;

	for (int i = 0; i < LINES_MAX; i++) {
		if (!m->lines[i].pcm)
			slot = &m->lines[i];
		else if (!strcmp(m->lines[i].name, name))
			return; /* still closing: it cannot be opened twice */
	}
	if (!slot)
		return;
	slot->pcm = mg_pcm_start(&config);
	if (!slot->pcm) {
		m->retry_at = now + RETRY_SECONDS;
		return;
	}
	snprintf(slot->name, sizeof(slot->name), "%s", name);
	slot->on_bluetooth = bluetooth;
	slot->leaving = false;
}

void mg_microphone_service(mg_microphone *m, double now)
{
	bool recording = mg_server_capturing(m->server) > 0;
	bool bluetooth;
	const char *device;
	bool open = false;

	look_at_lines(m, now);
	device = wanted(m, now, &bluetooth);
	if (recording)
		m->idle_since = now;
	for (int i = 0; i < LINES_MAX; i++) {
		line *l = &m->lines[i];

		if (!l->pcm || l->leaving)
			continue;
		if (strcmp(l->name, device) != 0 ||
		    (!recording && now - m->idle_since > IDLE_CLOSE_SECONDS))
			leave(l);
		else
			open = true;
	}
	if (!open && recording && now >= m->retry_at)
		open_line(m, device, bluetooth, now);
}

bool mg_microphone_stop(mg_microphone *m)
{
	bool ended = true;

	for (int i = 0; i < LINES_MAX; i++) {
		if (!m->lines[i].pcm)
			continue;
		leave(&m->lines[i]);
		ended = ended && mg_pcm_status(m->lines[i].pcm) == MG_PCM_ENDED;
	}
	return ended;
}

void mg_microphone_destroy(mg_microphone *m)
{
	if (!m)
		return;
	for (int i = 0; i < LINES_MAX; i++)
		mg_pcm_free(m->lines[i].pcm);
	free(m);
}
