/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/mixer.h"

#include "mixer_gpd/bluetooth.h"
#include "mixer_gpd/client.h"
#include "mixer_gpd/route_switch.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define FIXED 8
#define INPUT_FIRST 4 /* names[4..] are capture controls */
#define BT_FIRST_SNAPSHOT_MS 300
#define BT_SAVED 8
#define BT_KNOWN 8
#define BT_DEFAULT_VOLUME 50 /* when unmuting a device that was never heard */

struct mg_mixer {
	snd_mixer_t *handle;
	snd_hctl_elem_t *dac_routes[2];
	snd_mixer_elem_t *elements[FIXED];
	mg_control controls[FIXED]; /* demo values */
	mg_direction directions[FIXED];
	mg_client *client; /* the mixing daemon */
	mg_daemon_state daemon;
	bool daemon_up;
	/* bluetooth-daemon; NULL for the simulated devices of the demo */
	mg_bt *bt;
	mg_bt_device devices[MG_BT_DEVICES_MAX];
	char device_names[MG_BT_DEVICES_MAX][MG_BT_NAME_MAX + 32];
	size_t device_count;
	/* the volume a muted device had, to give it back */
	struct {
		char addr[MG_BT_ADDR_LENGTH + 1];
		int volume;
	} saved[BT_SAVED];
	size_t saved_next;
	/* the names of the devices seen, to name one that left */
	struct {
		char addr[MG_BT_ADDR_LENGTH + 1];
		char name[MG_BT_NAME_MAX];
	} known[BT_KNOWN];
	size_t known_next;
	/* controls of the card, then one per Bluetooth device, then one control
	 * per player of the daemon */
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
	mg_bt_destroy(mixer->bt);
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

/* Bluetooth devices of the demo, when no daemon is given to talk to. */
static const mg_bt_device demo_devices[] = {
    {"01020304050601", "Demo Headset", MG_BT_STREAMING, 40, 1},
    {"aabbccddeeff01", "Demo Speaker", MG_BT_READY, 70, 1},
};

/* Index of the first player: the Bluetooth devices come before them. */
static size_t first_player(const mg_mixer *m)
{
	return m->fixed + m->device_count;
}

static void recount(mg_mixer *m)
{
	m->count = first_player(m) + m->daemon.count;
}

/* "Bluetooth <name>" for each device; the address tells apart equal names. */
static void name_devices(mg_mixer *m)
{
	for (size_t i = 0; i < m->device_count; i++) {
		const mg_bt_device *d = &m->devices[i];
		const char *label = d->name[0] ? d->name : d->addr;
		bool twin = false;

		for (size_t j = 0; j < m->device_count; j++)
			twin = twin ||
			       (j != i && !strcmp(m->devices[j].name, d->name));
		if (twin && d->name[0])
			snprintf(m->device_names[i], sizeof(m->device_names[i]),
				 "Bluetooth %s (%.12s)", label, d->addr);
		else
			snprintf(m->device_names[i], sizeof(m->device_names[i]),
				 "Bluetooth %s", label);
	}
}

static void remember_names(mg_mixer *m)
{
	for (size_t i = 0; i < m->device_count; i++) {
		const mg_bt_device *d = &m->devices[i];
		size_t slot = m->known_next;

		for (size_t j = 0; j < BT_KNOWN; j++)
			if (!strcasecmp(m->known[j].addr, d->addr))
				slot = j;
		if (slot == m->known_next)
			m->known_next = (m->known_next + 1) % BT_KNOWN;
		memcpy(m->known[slot].addr, d->addr, sizeof(d->addr));
		memcpy(m->known[slot].name, d->name, sizeof(d->name));
	}
}

static void refresh_bluetooth(mg_mixer *m)
{
	if (!m->bt)
		return;
	mg_bt_poll(m->bt, mg_bt_now());
	m->device_count = mg_bt_count(m->bt);
	for (size_t i = 0; i < m->device_count; i++)
		m->devices[i] = *mg_bt_device_at(m->bt, i);
	name_devices(m);
	remember_names(m);
	recount(m);
}

/* A short-lived command waits for the first snapshot, but not for a daemon
 * that is not there. */
static void wait_first_snapshot(mg_mixer *m)
{
	uint64_t deadline = mg_bt_now() + BT_FIRST_SNAPSHOT_MS;

	for (;;) {
		uint64_t now = mg_bt_now();
		struct pollfd wait = {mg_bt_descriptor(m->bt), POLLIN, 0};

		if (!mg_bt_poll(m->bt, now) || mg_bt_synced(m->bt) ||
		    now >= deadline)
			return;
		poll(&wait, 1, (int)(deadline - now));
	}
}

/*
 * The Bluetooth devices come from bluetooth-daemon, or from the demo when it
 * has no socket of its own (MIXER_BLUETOOTH_SOCKET) to talk to.
 */
static void open_bluetooth(mg_mixer *m)
{
	const char *socket = getenv("MIXER_BLUETOOTH_SOCKET");

	if (m->demo && !(socket && *socket)) {
		m->device_count = sizeof(demo_devices) / sizeof(*demo_devices);
		memcpy(m->devices, demo_devices, sizeof(demo_devices));
		name_devices(m);
		recount(m);
		return;
	}
	m->bt = mg_bt_create(NULL);
	if (m->bt) {
		wait_first_snapshot(m);
		refresh_bluetooth(m);
	}
}

static void open_demo(mg_mixer *m)
{
	for (size_t i = 0; i < FIXED; i++)
		m->controls[i] =
		    (mg_control){names[i], i != 1 && i != 5,
				 i != 3,   50,
				 false,	   i < 4 ? MG_OUTPUT : MG_INPUT,
				 NULL};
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
		m->daemon.routes[i].mode = MG_OUTPUT_DEFAULT;
	}
	m->daemon.routes_known = true;
	m->daemon.rms_db = -60;
	m->daemon.peak_db = -60;
	m->count = m->fixed + m->daemon.count;
	open_bluetooth(m);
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
	open_bluetooth(m);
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
	recount(m);
}

int mg_refresh(mg_mixer *m)
{
	refresh_bluetooth(m);
	if (m->demo)
		return 0;
	refresh_daemon(m);
	return snd_mixer_handle_events(m->handle);
}

/* Index of the Bluetooth device the daemon was asked to play on, or -1. */
static long chosen_device(const mg_mixer *m)
{
	for (size_t i = 0; i < m->device_count; i++)
		if (!strcasecmp(m->devices[i].addr, m->daemon.output_addr))
			return (long)i;
	return -1;
}

int mg_output_label(const mg_mixer *m, char *buffer, size_t size)
{
	long device;

	if (!m->daemon_up)
		return -ENOTCONN;
	switch (m->daemon.output_mode) {
	case MG_OUTPUT_CARD:
		snprintf(buffer, size, "Card");
		break;
	case MG_OUTPUT_DEVICE:
		device = chosen_device(m);
		if (device >= 0 && m->devices[device].name[0])
			snprintf(buffer, size, "%s", m->devices[device].name);
		else
			snprintf(buffer, size, "%s", m->daemon.output_addr);
		break;
	default:
		snprintf(buffer, size, "Auto");
	}
	return 0;
}

/* Asks the daemon (the demo only remembers it) and shows the choice at once. */
static int set_output(mg_mixer *m, int mode, const char *address)
{
	int rc = 0;

	if (!m->demo)
		rc = mg_client_set_output(m->client, mode, address);
	if (rc < 0)
		return rc;
	m->daemon.output_mode = mode;
	snprintf(m->daemon.output_addr, sizeof(m->daemon.output_addr), "%s",
		 address ? address : "");
	return 0;
}

int mg_output_next(mg_mixer *m)
{
	long device = chosen_device(m);
	size_t current = 0; /* 0 Auto, 1 Card, 2 + i the device i */
	size_t next;

	if (!m->daemon_up)
		return -ENOTCONN;
	if (m->daemon.output_mode == MG_OUTPUT_CARD)
		current = 1;
	else if (m->daemon.output_mode == MG_OUTPUT_DEVICE && device >= 0)
		current = 2 + (size_t)device;
	next = (current + 1) % (2 + m->device_count);
	if (next == 0)
		return set_output(m, MG_OUTPUT_AUTO, NULL);
	if (next == 1)
		return set_output(m, MG_OUTPUT_CARD, NULL);
	return set_output(m, MG_OUTPUT_DEVICE, m->devices[next - 2].addr);
}

/* The address of a device, by its name or its address; NULL for none. */
static const char *address_of(const mg_mixer *m, const char *what)
{
	for (size_t i = 0; i < m->device_count; i++) {
		const char *full = m->device_names[i];

		if (!strcasecmp(what, m->devices[i].addr) ||
		    !strcasecmp(what, m->devices[i].name) ||
		    !strcasecmp(what, full) ||
		    !strcasecmp(what, full + strlen("Bluetooth ")))
			return m->devices[i].addr;
	}
	return NULL;
}

int mg_output_set(mg_mixer *m, const char *what)
{
	const char *address;

	if (!m->daemon_up)
		return -ENOTCONN;
	if (!strcasecmp(what, "auto"))
		return set_output(m, MG_OUTPUT_AUTO, NULL);
	if (!strcasecmp(what, "card"))
		return set_output(m, MG_OUTPUT_CARD, NULL);
	address = address_of(m, what);
	return address ? set_output(m, MG_OUTPUT_DEVICE, address) : -ENOENT;
}

/* The output of the application at index, or NULL. */
static const mg_route_info *app_route(const mg_mixer *m, size_t index)
{
	if (index < first_player(m) || index >= m->count ||
	    !m->daemon.routes_known)
		return NULL;
	return &m->daemon.routes[index - first_player(m)];
}

/* The name of a device, even when it is gone, or its address. */
static const char *device_label(const mg_mixer *m, const char *address)
{
	for (size_t i = 0; i < m->device_count; i++)
		if (!strcasecmp(m->devices[i].addr, address))
			return m->device_names[i] + strlen("Bluetooth ");
	for (size_t i = 0; i < BT_KNOWN; i++)
		if (!strcasecmp(m->known[i].addr, address) &&
		    m->known[i].name[0])
			return m->known[i].name;
	return address;
}

/* Whether the card plays an application sent to a device. */
static bool on_card(const mg_mixer *m, const mg_route_info *route)
{
	if (route->mode != MG_OUTPUT_DEVICE)
		return false;
	if (!m->demo)
		return route->plays == MG_OUTPUT_CARD;
	for (size_t i = 0; i < m->device_count; i++)
		if (!strcasecmp(m->devices[i].addr, route->addr))
			return m->devices[i].state == MG_BT_CONNECTING;
	return true;
}

int mg_app_output_label(const mg_mixer *m, size_t index, char *buffer,
			size_t size)
{
	const mg_route_info *route = app_route(m, index);

	if (!route)
		return -ENOTSUP;
	if (route->mode == MG_OUTPUT_DEVICE)
		snprintf(buffer, size, "%s%s", device_label(m, route->addr),
			 on_card(m, route) ? " (on Card)" : "");
	else
		snprintf(buffer, size, "%s",
			 route->mode == MG_OUTPUT_CARD ? "Card" : "Default");
	return 0;
}

int mg_app_output_set(mg_mixer *m, size_t index, const char *what)
{
	const mg_route_info *known = app_route(m, index);
	mg_route_info route = {.mode = MG_OUTPUT_DEVICE};
	const char *address = NULL;
	int rc;

	if (!known)
		return -ENOTSUP;
	if (known->mode == MG_OUTPUT_DEVICE && !strcasecmp(what, known->addr))
		return 0; /* its own, maybe gone */
	if (!strcasecmp(what, "default")) {
		route.mode = MG_OUTPUT_DEFAULT;
	} else if (!strcasecmp(what, "card")) {
		route.mode = MG_OUTPUT_CARD;
	} else {
		address = address_of(m, what);
		if (!address)
			return -ENOENT;
		snprintf(route.addr, sizeof(route.addr), "%s", address);
	}
	index -= first_player(m);
	if (!m->demo) {
		rc = mg_client_set_app_output(m->client,
					      m->daemon.clients[index].id,
					      route.mode, address);
		if (rc < 0)
			return rc;
	}
	m->daemon.routes[index] = route;
	return 0;
}

size_t mg_app_outputs(const mg_mixer *m, size_t index,
		      mg_app_output outputs[MG_APP_OUTPUTS_MAX], size_t *chosen)
{
	const mg_route_info *route = app_route(m, index);
	size_t n = 0;

	if (!route)
		return 0;
	outputs[n++] = (mg_app_output){"Default", "default"};
	outputs[n++] = (mg_app_output){"Card", "card"};
	*chosen = route->mode == MG_OUTPUT_CARD ? 1 : 0;
	for (size_t i = 0; i < m->device_count; i++, n++) {
		if (route->mode == MG_OUTPUT_DEVICE &&
		    !strcasecmp(m->devices[i].addr, route->addr))
			*chosen = n;
		snprintf(outputs[n].label, sizeof(outputs[n].label), "%s",
			 device_label(m, m->devices[i].addr));
		snprintf(outputs[n].what, sizeof(outputs[n].what), "%s",
			 m->devices[i].addr);
	}
	if (route->mode == MG_OUTPUT_DEVICE && !*chosen) {
		*chosen = n;
		snprintf(outputs[n].label, sizeof(outputs[n].label),
			 "%s (absent)", device_label(m, route->addr));
		snprintf(outputs[n].what, sizeof(outputs[n].what), "%s",
			 route->addr);
		n++;
	}
	return n;
}

/* Index of the Bluetooth device whose microphone was chosen, or -1. */
static long chosen_microphone(const mg_mixer *m)
{
	for (size_t i = 0; i < m->device_count; i++)
		if (!strcasecmp(m->devices[i].addr, m->daemon.input_addr))
			return (long)i;
	return -1;
}

int mg_input_label(const mg_mixer *m, char *buffer, size_t size)
{
	long device;

	if (!m->daemon_up)
		return -ENOTCONN;
	if (m->daemon.input_mode != MG_INPUT_DEVICE) {
		snprintf(buffer, size, "Card");
		return 0;
	}
	device = chosen_microphone(m);
	if (device >= 0 && m->devices[device].name[0])
		snprintf(buffer, size, "%s", m->devices[device].name);
	else
		snprintf(buffer, size, "%s", m->daemon.input_addr);
	return 0;
}

static int set_input(mg_mixer *m, int mode, const char *address)
{
	int rc = 0;

	if (!m->demo)
		rc = mg_client_set_input(m->client, mode, address);
	if (rc < 0)
		return rc;
	m->daemon.input_mode = mode;
	snprintf(m->daemon.input_addr, sizeof(m->daemon.input_addr), "%s",
		 address ? address : "");
	return 0;
}

int mg_input_next(mg_mixer *m)
{
	long device = chosen_microphone(m);
	size_t current = 0; /* 0 the card, 1 + i the device i */
	size_t next;

	if (!m->daemon_up)
		return -ENOTCONN;
	if (m->daemon.input_mode == MG_INPUT_DEVICE && device >= 0)
		current = 1 + (size_t)device;
	next = (current + 1) % (1 + m->device_count);
	if (next == 0)
		return set_input(m, MG_INPUT_CARD, NULL);
	return set_input(m, MG_INPUT_DEVICE, m->devices[next - 1].addr);
}

int mg_input_set(mg_mixer *m, const char *what)
{
	const char *address;

	if (!m->daemon_up)
		return -ENOTCONN;
	if (!strcasecmp(what, "card"))
		return set_input(m, MG_INPUT_CARD, NULL);
	address = address_of(m, what);
	return address ? set_input(m, MG_INPUT_DEVICE, address) : -ENOENT;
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
			 m->directions[index],
			 NULL};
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

static void read_device(const mg_mixer *m, size_t i, mg_control *control)
{
	static const char *const states[] = {"CONNECT", "READY", "PLAYING"};
	const mg_bt_device *d = &m->devices[i];
	bool known = d->volume >= 0;

	*control = (mg_control){m->device_names[i],
				known,
				known,
				known ? d->volume : 0,
				known && d->volume == 0,
				MG_OUTPUT,
				states[d->state]};
}

int mg_read(mg_mixer *m, size_t index, mg_control *control)
{
	if (index >= m->count)
		return -EINVAL;
	if (index >= first_player(m)) {
		const mg_client_info *p =
		    &m->daemon.clients[index - first_player(m)];

		*control = (mg_control){p->id,	       true,   true, p->percent,
					p->muted != 0, MG_APP, NULL};
		return 0;
	}
	if (index >= m->fixed) {
		read_device(m, index - m->fixed, control);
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
	mg_client_info *p = &m->daemon.clients[index - first_player(m)];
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

/* The volume the device had before it was muted. */
static int recall(const mg_mixer *m, const char *addr)
{
	for (size_t i = 0; i < BT_SAVED; i++)
		if (!strcmp(m->saved[i].addr, addr) && m->saved[i].volume > 0)
			return m->saved[i].volume;
	return BT_DEFAULT_VOLUME;
}

static void remember(mg_mixer *m, const char *addr, int volume)
{
	size_t slot = m->saved_next;

	for (size_t i = 0; i < BT_SAVED; i++)
		if (!strcmp(m->saved[i].addr, addr))
			slot = i;
	if (slot == m->saved_next)
		m->saved_next = (m->saved_next + 1) % BT_SAVED;
	memcpy(m->saved[slot].addr, addr, sizeof(m->saved[slot].addr));
	m->saved[slot].volume = volume;
}

/*
 * A Bluetooth device: its volume lives in bluetooth-daemon. Muting sets it to
 * 0 and remembers it; unmuting gives it back.
 */
static int change_device(mg_mixer *m, size_t index, int delta, bool toggle)
{
	mg_bt_device *d = &m->devices[index - m->fixed];
	int target;

	if (d->volume < 0)
		return -ENOTSUP;
	if (toggle) {
		if (d->volume > 0)
			remember(m, d->addr, d->volume);
		target = d->volume > 0 ? 0 : recall(m, d->addr);
	} else {
		if (delta < -100 || delta > 100)
			return -EINVAL;
		target = d->volume + delta;
		target = target < 0 ? 0 : (target > 100 ? 100 : target);
	}
	if (target == d->volume)
		return 0;
	if (m->bt) {
		int rc = mg_bt_volume(m->bt, d->addr, target);

		if (rc < 0)
			return rc;
		mg_bt_note_volume(m->bt, d->addr, target);
	}
	d->volume = target;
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
	if (index >= first_player(m))
		return change_player(m, index, delta, toggle);
	if (index >= m->fixed)
		return change_device(m, index, delta, toggle);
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
