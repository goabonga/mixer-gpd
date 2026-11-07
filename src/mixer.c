/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/mixer.h"

#include "mixer_gpd/client.h"
#include "mixer_gpd/route_switch.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIXED 8
#define INPUT_FIRST 4 /* names[4..] are capture controls */

struct mg_mixer {
	snd_mixer_t *handle;
	snd_hctl_elem_t *dac_routes[2];
	snd_mixer_elem_t *elements[FIXED];
	mg_control controls[FIXED]; /* demo values */
	mg_direction directions[FIXED];
	mg_client *client; /* the mixing daemon */
	mg_daemon_state daemon;
	bool daemon_up;
	/* controls of the card, then one control per player of the daemon */
	size_t fixed;
	size_t count;
	bool demo;
};

static const char *const names[FIXED] = {
    "Speaker", "Ext Spk",     "Headphone", "DAC1",
    "ADC",     "Headset Mic", "Int Mic",   "Int Analog Mic",
};

const char *mg_error(int error)
{
	return snd_strerror(error);
}

size_t mg_count(const mg_mixer *mixer)
{
	return mixer->count;
}

void mg_close(mg_mixer *mixer)
{
	if (!mixer)
		return;
	if (mixer->handle)
		snd_mixer_close(mixer->handle);
	mg_client_destroy(mixer->client);
	free(mixer);
}

/* Players of the demo daemon: enough of them to scroll and to check the layout.
 */
static const struct {
	const char *id;
	const char *name;
	int percent;
	bool muted;
} demo_players[] = {
    {"mpg123-1", "mpg123", 100, false},	   {"mpg123-2", "mpg123", 100, false},
    {"firefox-1", "firefox", 80, false},   {"mpv-1", "mpv", 65, false},
    {"spotify-1", "spotify", 35, false},   {"vlc-1", "vlc", 100, true},
    {"chromium-1", "chromium", 50, false}, {"aplay-1", "aplay", 20, false},
};

static void open_demo(mg_mixer *m)
{
	for (size_t i = 0; i < FIXED; i++)
		m->controls[i] =
		    (mg_control){names[i], i != 1 && i != 5,
				 i != 3,   50,
				 false,	   i < 4 ? MG_OUTPUT : MG_INPUT};
	m->fixed = FIXED;
	m->daemon_up = true;
	m->daemon.count = sizeof(demo_players) / sizeof(*demo_players);
	for (unsigned int i = 0; i < m->daemon.count; i++) {
		mg_client_info *p = &m->daemon.clients[i];

		snprintf(p->id, sizeof(p->id), "%s", demo_players[i].id);
		snprintf(p->name, sizeof(p->name), "%s", demo_players[i].name);
		p->pid = 1000 + (int)i;
		p->percent = demo_players[i].percent;
		p->muted = demo_players[i].muted;
		p->rms_db = -60;
		p->peak_db = -60;
	}
	m->daemon.rms_db = -60;
	m->daemon.peak_db = -60;
	m->count = m->fixed + m->daemon.count;
}

/* The raw DAC1 routes: unlike the simple switches they gate the audio. */
static void find_routes(mg_mixer *m, const char *card)
{
	static const char *const routes[] = {"DAC1 MIXL DAC1 Switch",
					     "DAC1 MIXR DAC1 Switch"};
	snd_hctl_t *hctl = NULL;

	if (snd_mixer_get_hctl(m->handle, card, &hctl) < 0)
		return;
	for (int i = 0; i < 2; i++) {
		snd_ctl_elem_id_t *id;

		snd_ctl_elem_id_alloca(&id);
		snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
		snd_ctl_elem_id_set_name(id, routes[i]);
		m->dac_routes[i] = snd_hctl_find_elem(hctl, id);
	}
}

static bool usable(snd_mixer_elem_t *e, bool input)
{
	if (!e || !snd_mixer_selem_is_active(e))
		return false;
	if (input)
		return snd_mixer_selem_has_capture_volume(e) ||
		       snd_mixer_selem_has_capture_switch(e);
	return snd_mixer_selem_has_playback_volume(e) ||
	       snd_mixer_selem_has_playback_switch(e);
}

int mg_open(mg_mixer **out, const char *card, bool demo)
{
	mg_mixer *m = calloc(1, sizeof(*m));
	int rc;

	*out = NULL;
	if (!m)
		return -ENOMEM;
	m->demo = demo;
	if (demo) {
		open_demo(m);
		*out = m;
		return 0;
	}
	rc = snd_mixer_open(&m->handle, 0);
	if (rc >= 0)
		rc = snd_mixer_attach(m->handle, card);
	if (rc >= 0)
		rc = snd_mixer_selem_register(m->handle, NULL, NULL);
	if (rc >= 0)
		rc = snd_mixer_load(m->handle);
	if (rc < 0) {
		mg_close(m);
		return rc;
	}
	find_routes(m, card);
	for (size_t i = 0; i < FIXED; i++) {
		snd_mixer_selem_id_t *id;
		snd_mixer_elem_t *e;
		bool input = i >= INPUT_FIRST;

		snd_mixer_selem_id_alloca(&id);
		snd_mixer_selem_id_set_name(id, names[i]);
		snd_mixer_selem_id_set_index(id, 0);
		e = snd_mixer_find_selem(m->handle, id);
		if (!usable(e, input))
			continue;
		m->directions[m->count] = input ? MG_INPUT : MG_OUTPUT;
		m->elements[m->count++] = e;
	}
	if (!m->count) {
		mg_close(m);
		return -ENOENT;
	}
	m->fixed = m->count;
	m->client = mg_client_create(NULL);
	*out = m;
	return 0;
}

static void refresh_daemon(mg_mixer *m)
{
	mg_daemon_state state;

	m->daemon_up = mg_client_state(m->client, &state) == 0;
	if (m->daemon_up)
		m->daemon = state;
	else
		m->daemon.count = 0;
	m->count = m->fixed + m->daemon.count;
}

int mg_refresh(mg_mixer *m)
{
	if (m->demo)
		return 0;
	refresh_daemon(m);
	return snd_mixer_handle_events(m->handle);
}

bool mg_output_level(const mg_mixer *m, double *rms_db, double *peak_db,
		     bool *clipping)
{
	if (!m->daemon_up)
		return false;
	*rms_db = m->daemon.rms_db;
	*peak_db = m->daemon.peak_db;
	*clipping = m->daemon.clipped;
	return true;
}

/* First channel the control has: the reference for its level. */
static snd_mixer_selem_channel_id_t channel(snd_mixer_elem_t *e, bool input)
{
	for (int c = 0; c <= SND_MIXER_SCHN_LAST; c++) {
		snd_mixer_selem_channel_id_t id =
		    (snd_mixer_selem_channel_id_t)c;

		if (input ? snd_mixer_selem_has_capture_channel(e, id)
			  : snd_mixer_selem_has_playback_channel(e, id))
			return id;
	}
	return SND_MIXER_SCHN_FRONT_LEFT;
}

static int volume_range(snd_mixer_elem_t *e, bool input, long *lo, long *hi)
{
	return input ? snd_mixer_selem_get_capture_volume_range(e, lo, hi)
		     : snd_mixer_selem_get_playback_volume_range(e, lo, hi);
}

static int volume_value(snd_mixer_elem_t *e, bool input, long *value)
{
	return input ? snd_mixer_selem_get_capture_volume(e, channel(e, true),
							  value)
		     : snd_mixer_selem_get_playback_volume(e, channel(e, false),
							   value);
}

static bool is_dac1(const mg_mixer *m, const mg_control *c)
{
	return c->direction == MG_OUTPUT && !strcmp(c->name, "DAC1") &&
	       (m->dac_routes[0] || m->dac_routes[1]);
}

static int read_card_control(const mg_mixer *m, size_t index,
			     mg_control *control)
{
	snd_mixer_elem_t *e = m->elements[index];
	bool input = m->directions[index] == MG_INPUT;
	int rc;

	*control =
	    (mg_control){snd_mixer_selem_get_name(e),
			 (input ? snd_mixer_selem_has_capture_volume(e)
				: snd_mixer_selem_has_playback_volume(e)) != 0,
			 (input ? snd_mixer_selem_has_capture_switch(e)
				: snd_mixer_selem_has_playback_switch(e)) != 0,
			 0,
			 false,
			 m->directions[index]};
	if (control->volume_available) {
		long lo;
		long hi;
		long value;

		rc = volume_range(e, input, &lo, &hi);
		if (rc >= 0)
			rc = volume_value(e, input, &value);
		if (rc < 0)
			return rc;
		control->percent = mg_volume_percent(lo, hi, value);
	}
	if (control->switch_available) {
		int on;

		rc = input ? snd_mixer_selem_get_capture_switch(
				 e, channel(e, true), &on)
			   : snd_mixer_selem_get_playback_switch(
				 e, channel(e, false), &on);
		if (rc < 0)
			return rc;
		control->muted = !on;
	}
	if (is_dac1(m, control)) {
		bool route_muted;

		rc = mg_routes_read((snd_hctl_elem_t *const *)m->dac_routes,
				    &route_muted);
		if (rc < 0)
			return rc;
		control->muted = control->muted || route_muted;
		control->switch_available = true;
	}
	return 0;
}

int mg_read(mg_mixer *m, size_t index, mg_control *control)
{
	if (index >= m->count)
		return -EINVAL;
	if (index >= m->fixed) {
		const mg_client_info *p = &m->daemon.clients[index - m->fixed];

		*control = (mg_control){p->id,	    true,	   true,
					p->percent, p->muted != 0, MG_APP};
		return 0;
	}
	if (m->demo) {
		*control = m->controls[index];
		return 0;
	}
	return read_card_control(m, index, control);
}

int mg_volume_percent(long lo, long hi, long value)
{
	/* rounded, like amixer */
	return hi > lo ? (int)(((value - lo) * 100 + (hi - lo) / 2) / (hi - lo))
		       : 0;
}

long mg_volume_target(long lo, long hi, long current, int delta)
{
	long span;
	long steps;
	long value;

	if (hi <= lo || delta == 0)
		return current;
	span =
	    (hi - lo) * (long)delta; /* delta percent of the range, times 100 */
	steps = (span >= 0 ? span + 50 : span - 50) / 100;
	/* A coarse control (88 steps: one is 1.15 %) must still move on a
	 * request of 1 %. */
	if (steps == 0)
		steps = delta > 0 ? 1 : -1;
	value = current + steps;
	if (value < lo)
		return lo;
	return value > hi ? hi : value;
}

/* A player: its volume and mute live in the daemon. */
static int change_player(mg_mixer *m, size_t index, int delta, bool toggle)
{
	mg_client_info *p = &m->daemon.clients[index - m->fixed];
	int percent = p->percent;
	int muted = p->muted;
	int rc;

	if (toggle) {
		muted = !muted;
	} else {
		if (delta < -100 || delta > 100)
			return -EINVAL;
		percent += delta;
		if (percent < 0)
			percent = 0;
		if (percent > 100)
			percent = 100;
	}
	if (!m->demo) {
		rc = mg_client_set(m->client, p->id, percent, muted);
		if (rc < 0)
			return rc;
	}
	p->percent = percent;
	p->muted = muted;
	return 0;
}

static int toggle_card_control(mg_mixer *m, size_t index, const mg_control *c)
{
	snd_mixer_elem_t *e = m->elements[index];

	if (is_dac1(m, c)) {
		int rc = mg_routes_set((snd_hctl_elem_t *const *)m->dac_routes,
				       !c->muted);

		if (rc < 0)
			return rc;
		if (snd_mixer_selem_has_playback_switch(e))
			return snd_mixer_selem_set_playback_switch_all(
			    e, c->muted);
		return 0;
	}
	return c->direction == MG_INPUT
		   ? snd_mixer_selem_set_capture_switch_all(e, c->muted)
		   : snd_mixer_selem_set_playback_switch_all(e, c->muted);
}

static int change_card_volume(mg_mixer *m, size_t index, const mg_control *c,
			      int delta)
{
	snd_mixer_elem_t *e = m->elements[index];
	bool input = c->direction == MG_INPUT;
	long lo;
	long hi;
	long current;
	long value;
	int rc = volume_range(e, input, &lo, &hi);

	if (rc >= 0)
		rc = volume_value(e, input, &current);
	if (rc < 0)
		return rc;
	value = mg_volume_target(lo, hi, current, delta);
	return input ? snd_mixer_selem_set_capture_volume_all(e, value)
		     : snd_mixer_selem_set_playback_volume_all(e, value);
}

int mg_change(mg_mixer *m, size_t index, int delta, bool toggle)
{
	mg_control c;
	int rc = mg_read(m, index, &c);

	if (rc < 0)
		return rc;
	if (index >= m->fixed)
		return change_player(m, index, delta, toggle);
	if (toggle) {
		if (!c.switch_available)
			return -ENOTSUP;
		if (m->demo) {
			m->controls[index].muted = !c.muted;
			return 0;
		}
		return toggle_card_control(m, index, &c);
	}
	if (!c.volume_available)
		return -ENOTSUP;
	if (delta < -100 || delta > 100)
		return -EINVAL;
	if (m->demo) {
		int percent = c.percent + delta;

		m->controls[index].percent =
		    percent < 0 ? 0 : (percent > 100 ? 100 : percent);
		return 0;
	}
	return change_card_volume(m, index, &c, delta);
}
