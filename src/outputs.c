/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/outputs.h"

#include "mixer_gpd/pcm.h"
#include "mixer_gpd/proto.h"

#include <alsa/asoundlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define IDLE_CLOSE_SECONDS 2
#define CLOSING_SECONDS 1 /* longer than this, a PCM is not waited for */
#define CARD_RETRY_SECONDS 1
#define DEVICE_RETRY_SECONDS 5
#define PCM_NAME_MAX 96
#define FAILURES_MAX 8

typedef enum {
	CARD,
	DEVICE,
	NOWHERE /* without a card, so that the applications go on */
} place_kind;

typedef struct {
	place_kind kind;
	char address[MG_PROTO_ADDR_MAX]; /* of the DEVICE */
	bool automatic;			 /* to open with the PCM of automatic */
} place;

/* An output of the server: its number is its index, and 0 is none. */
typedef struct {
	mg_outputs *owner;
	unsigned int number;
	mg_pcm *pcm; /* NULL: free */
	place where;
	char name[PCM_NAME_MAX];
	double used_at; /* when an application last played there */
	bool leaving;	/* told to close: it plays no application */
	double leaving_at;
} output;

/* A device that failed is left alone for a while. */
typedef struct {
	char address[MG_PROTO_ADDR_MAX];
	double until;
} failure;

struct mg_outputs {
	mg_outputs_config config;
	mg_server *server;
	const mg_bt *bt;
	output outputs[MG_SERVER_OUTPUTS];
	failure failures[FAILURES_MAX];
	unsigned int next_failure;
	double card_retry_at;
	char announced[PCM_NAME_MAX];
	/* the device automatic plays on: kept while something plays */
	char automatic[MG_PROTO_ADDR_MAX];
	double automatic_at;
};

mg_outputs *mg_outputs_create(const mg_outputs_config *config,
			      mg_server *server, const mg_bt *bt)
{
	mg_outputs *o = calloc(1, sizeof(*o));

	if (!o)
		return NULL;
	o->config = *config;
	o->server = server;
	o->bt = bt;
	for (unsigned int i = 0; i < MG_SERVER_OUTPUTS; i++) {
		o->outputs[i].owner = o;
		o->outputs[i].number = i;
	}
	return o;
}

/* Called by the thread of the output. */
static void mix(void *context, int16_t *block, uint32_t frames)
{
	const output *out = context;

	mg_server_mix(out->owner->server, out->number, block, frames);
}

static bool same_place(const place *a, const place *b)
{
	return a->kind == b->kind && !strcasecmp(a->address, b->address);
}

/* ---- where to play ---- */

static bool device_usable(const mg_outputs *o, const char *address, double now)
{
	const mg_bt_device *device = o->bt ? mg_bt_find(o->bt, address) : NULL;

	if (!device || device->state == MG_BT_CONNECTING)
		return false;
	for (int i = 0; i < FAILURES_MAX; i++)
		if (!strcasecmp(o->failures[i].address, address) &&
		    now < o->failures[i].until)
			return false;
	for (int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		const output *out = &o->outputs[i];

		/* a PCM that does not close cannot be opened again */
		if (out->pcm && out->leaving && out->where.kind == DEVICE &&
		    !strcasecmp(out->where.address, address) &&
		    now - out->leaving_at > CLOSING_SECONDS)
			return false;
	}
	return true;
}

/* The device a controller chose while it can be used, or else the card. */
static place place_of_device(const mg_outputs *o, const char *address,
			     double now)
{
	place where = {.kind = CARD};

	if (device_usable(o, address, now)) {
		where.kind = DEVICE;
		snprintf(where.address, sizeof(where.address), "%s", address);
	}
	return where;
}

/*
 * Automatic: the device that came last, and then the same one for as long as
 * something plays there, whatever else comes. Without a device, the card.
 */
static place automatic_place(mg_outputs *o, double now)
{
	const mg_bt_device *device = NULL;
	place where;

	if (!o->bt)
		return (place){.kind = CARD};
	if (now - o->automatic_at <= IDLE_CLOSE_SECONDS)
		device = mg_bt_find(o->bt, o->automatic);
	if (!device || device->state == MG_BT_CONNECTING)
		device = mg_bt_latest(o->bt);
	if (!device)
		return (place){.kind = CARD};
	snprintf(o->automatic, sizeof(o->automatic), "%s", device->addr);
	where = place_of_device(o, device->addr, now);
	/* among several devices, which one plays has to be certain */
	where.automatic = !o->config.any_device || mg_bt_count(o->bt) == 1;
	return where;
}

static place default_place(mg_outputs *o, double now)
{
	char address[MG_PROTO_ADDR_MAX];
	int mode = mg_server_output(o->server, address);

	if (mode == MG_OUTPUT_AUTO)
		return automatic_place(o, now);
	if (mode == MG_OUTPUT_DEVICE)
		return place_of_device(o, address, now);
	return (place){.kind = CARD};
}

/* The place of an application: the one chosen for it, or the default. */
static place player_place(const mg_outputs *o, const mg_server_player *player,
			  const place *common, double now)
{
	if (player->mode == MG_OUTPUT_DEVICE)
		return place_of_device(o, player->address, now);
	if (player->mode == MG_OUTPUT_CARD)
		return (place){.kind = CARD};
	return *common;
}

/* ---- the outputs ---- */

/* The output at a place that is not closing, or NULL. */
static output *find_output(mg_outputs *o, const place *where)
{
	for (int i = 1; i < MG_SERVER_OUTPUTS; i++)
		if (o->outputs[i].pcm && !o->outputs[i].leaving &&
		    same_place(&o->outputs[i].where, where))
			return &o->outputs[i];
	return NULL;
}

/* Closes an output, without waiting for it. Its applications wait. */
static void leave(mg_outputs *o, output *out, double now)
{
	mg_server_detach(o->server, out->number);
	mg_pcm_stop(out->pcm);
	out->leaving = true;
	out->leaving_at = now;
}

static void note_failure(mg_outputs *o, const place *where, double now)
{
	failure *slot = NULL;

	if (where->kind != DEVICE) {
		o->card_retry_at = now + CARD_RETRY_SECONDS;
		return;
	}
	for (int i = 0; i < FAILURES_MAX; i++)
		if (!strcasecmp(o->failures[i].address, where->address))
			slot = &o->failures[i];
	if (!slot)
		slot = &o->failures[o->next_failure++ % FAILURES_MAX];
	memcpy(slot->address, where->address, sizeof(slot->address));
	slot->until = now + DEVICE_RETRY_SECONDS;
}

static void name_pcm(const mg_outputs *o, const place *where, char *name,
		     size_t size)
{
	char text[MG_BT_ADDR_TEXT];

	if (where->kind == CARD)
		snprintf(name, size, "%s", o->config.card);
	else if (where->kind == NOWHERE)
		snprintf(name, size, "nowhere");
	else if (where->automatic)
		snprintf(name, size, "%s", o->config.bluetooth);
	else if (mg_bt_address_text(where->address, text, sizeof(text)))
		snprintf(name, size, "%s:\"%s\"", o->config.by_address, text);
}

/* Opens an output at a place where there is none. NULL when it has to wait:
 * the same PCM is still closing. */
static output *open_output(mg_outputs *o, const place *where, double now)
{
	output *slot = NULL;
	mg_pcm_config config = {.rate = o->config.rate,
				.period = o->config.period,
				.wake = o->config.wake,
				.exchange = mix};

	for (int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		output *out = &o->outputs[i];

		if (!out->pcm)
			slot = slot ? slot : out;
		else if (same_place(&out->where, where))
			return NULL;
	}
	if (!slot)
		return NULL;
	name_pcm(o, where, slot->name, sizeof(slot->name));
	config.device = where->kind == NOWHERE ? NULL : slot->name;
	config.context = slot;
	slot->where = *where;
	slot->leaving = false;
	slot->used_at = now;
	slot->pcm = mg_pcm_start(&config);
	if (!slot->pcm) {
		note_failure(o, where, now);
		return NULL;
	}
	return slot;
}

static void look_at_outputs(mg_outputs *o, double now)
{
	for (int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		output *out = &o->outputs[i];

		if (!out->pcm)
			continue;
		if (mg_pcm_status(out->pcm) == MG_PCM_ENDED) {
			if (!out->leaving) {
				const char *why =
				    snd_strerror(mg_pcm_error(out->pcm));

				if (mg_pcm_opened(out->pcm))
					fprintf(stderr, "Output failed: %s\n",
						why);
				else
					fprintf(stderr, "Cannot open %s: %s\n",
						out->name, why);
				note_failure(o, &out->where, now);
				mg_server_detach(o->server, out->number);
			}
			mg_pcm_free(out->pcm);
			out->pcm = NULL;
		} else if (!out->leaving && mg_pcm_stuck(out->pcm)) {
			fprintf(stderr, "Output stuck: %s\n", out->name);
			note_failure(o, &out->where, now);
			leave(o, out, now);
		} else if (!out->leaving && out->where.kind == DEVICE) {
			const mg_bt_device *device =
			    mg_bt_find(o->bt, out->where.address);

			/* gone: nothing written there is heard any more */
			if (!device || device->state == MG_BT_CONNECTING)
				leave(o, out, now);
		}
	}
}

/* Whether the card cannot be played on for now: it failed, or never closes. */
static bool card_missing(const mg_outputs *o, double now)
{
	for (int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		const output *out = &o->outputs[i];

		if (out->pcm && out->leaving && out->where.kind == CARD &&
		    now - out->leaving_at > CLOSING_SECONDS)
			return true;
	}
	return now < o->card_retry_at;
}

/* The output an application has to be on, opened if there is none. */
static output *output_for(mg_outputs *o, place where, double now)
{
	output *out = find_output(o, &where);

	if (!out && where.kind == CARD && card_missing(o, now)) {
		where.kind = NOWHERE;
		out = find_output(o, &where);
	}
	return out ? out : open_output(o, &where, now);
}

/* Logs where the applications without an output of their own play. */
static void announce(mg_outputs *o, const output *out)
{
	if (out->where.kind == NOWHERE || !strcmp(o->announced, out->name))
		return;
	fprintf(stderr, "Output: %s\n", out->name);
	snprintf(o->announced, sizeof(o->announced), "%s", out->name);
}

/* Moves an application that plays to its output, once that one is open: until
 * then it goes on where it is, or waits. */
static void place_player(mg_outputs *o, const mg_server_player *player,
			 const place *where, double now)
{
	output *current = player->output ? &o->outputs[player->output] : NULL;
	output *wanted = output_for(o, *where, now);

	if (wanted)
		wanted->used_at = now;
	if (wanted && mg_pcm_status(wanted->pcm) == MG_PCM_RUNNING) {
		if (wanted != current) {
			mg_server_attach(o->server, player->slot,
					 wanted->number);
			if (current) /* closed, unless others play there */
				current->used_at = 0;
			if (player->mode != MG_OUTPUT_DEFAULT &&
			    wanted->where.kind != NOWHERE)
				fprintf(stderr, "Output of %s: %s\n",
					player->id, wanted->name);
		}
		if (player->mode == MG_OUTPUT_DEFAULT)
			announce(o, wanted);
	} else if (current) {
		current->used_at = now;
	}
}

void mg_outputs_service(mg_outputs *o, double now)
{
	mg_server_player players[MG_PROTO_CLIENTS_MAX];
	unsigned int count;
	place common;
	bool open = false;

	look_at_outputs(o, now);
	common = default_place(o, now);
	count = mg_server_players(o->server, players, MG_PROTO_CLIENTS_MAX);
	for (unsigned int i = 0; i < count; i++) {
		const mg_server_player *player = &players[i];
		place where = player_place(o, player, &common, now);

		mg_server_note_place(o->server, player->slot,
				     where.kind == DEVICE ? MG_OUTPUT_DEVICE
							  : MG_OUTPUT_CARD,
				     where.address);
		if (player->running) {
			if (player->mode == MG_OUTPUT_DEFAULT)
				o->automatic_at = now;
			place_player(o, player, &where, now);
		} else if (player->output &&
			   !same_place(&o->outputs[player->output].where,
				       &where)) {
			/* it must not start again where it was */
			mg_server_attach(o->server, player->slot, 0);
		}
	}
	for (unsigned int i = 0; i < count; i++) {
		unsigned int number =
		    mg_server_player_output(o->server, players[i].slot);

		if (players[i].running && number)
			o->outputs[number].used_at = now;
	}
	for (int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		output *out = &o->outputs[i];

		if (!out->pcm || out->leaving)
			continue;
		if (now - out->used_at > IDLE_CLOSE_SECONDS)
			leave(o, out, now);
		else if (out->where.kind != NOWHERE &&
			 mg_pcm_status(out->pcm) == MG_PCM_RUNNING)
			open = true;
	}
	mg_server_set_output_open(o->server, open);
}

bool mg_outputs_stop(mg_outputs *o)
{
	bool ended = true;

	for (int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		output *out = &o->outputs[i];

		if (!out->pcm)
			continue;
		mg_pcm_stop(out->pcm);
		ended = ended && mg_pcm_status(out->pcm) == MG_PCM_ENDED;
	}
	return ended;
}

void mg_outputs_destroy(mg_outputs *o)
{
	if (!o)
		return;
	for (int i = 1; i < MG_SERVER_OUTPUTS; i++)
		mg_pcm_free(o->outputs[i].pcm);
	free(o);
}
