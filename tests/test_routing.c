/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"

#include <alsa/asoundlib.h>
#include <string.h>

static const char *string(snd_config_t *config, const char *key)
{
	snd_config_t *node = NULL;
	const char *value = NULL;

	CHECK(snd_config_search(config, key, &node) == 0);
	if (node)
		CHECK(snd_config_get_string(node, &value) == 0);
	return value ? value : "";
}

static int integer(snd_config_t *config, const char *key, long *value)
{
	snd_config_t *node = NULL;

	return snd_config_search(config, key, &node) ||
	       snd_config_get_integer(node, value);
}

int main(void)
{
	snd_config_t *config = NULL;
	snd_config_t *node = NULL;
	snd_input_t *input = NULL;
	long permission = 0;

	CHECK(snd_config_top(&config) == 0);
	CHECK(snd_input_stdio_open(&input, "routing/99-mixer.conf", "r") == 0);
	CHECK(snd_config_load(config, input) == 0);
	snd_input_close(input);

	/* Playback goes default -> mixer_out (plug) -> mixer, the plugin
	 * of the daemon; capture stays on the codec. */
	CHECK(strcmp(string(config, "pcm.default.playback.pcm"), "mixer_out") ==
	      0);
	CHECK(strcmp(string(config, "pcm.default.capture.pcm"),
		     "mixer_input") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_out.type"), "plug") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_out.slave.pcm"), "mixer") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_out.slave.format"), "S16_LE") ==
	      0);
	CHECK(strcmp(string(config, "pcm.mixer.type"), "mixer") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_input_raw.slave.pcm"),
		     "hw:CARD=chtrt5645,DEV=0") == 0);

	/* a Bluetooth device chosen by its address, for the daemon */
	CHECK(strcmp(string(config, "pcm.mixer_bluetooth.type"), "plug") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_bluetooth.slave.pcm.type"),
		     "bluetooth") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_bluetooth.slave.pcm.device"),
		     "$ADDRESS") == 0);

	/* and the microphone of a device chosen by its address: mono */
	CHECK(strcmp(string(config, "pcm.mixer_bluetooth_in.type"), "plug") ==
	      0);
	CHECK(strcmp(string(config, "pcm.mixer_bluetooth_in.slave.pcm.type"),
		     "bluetooth") == 0);
	CHECK(strcmp(string(config, "pcm.mixer_bluetooth_in.slave.pcm.device"),
		     "$ADDRESS") == 0);
	{
		long channels = 0;

		CHECK(integer(config, "pcm.mixer_bluetooth_in.slave.channels",
			      &channels) == 0 &&
		      channels == 1);
	}

	/* the shared capture is private to the user */
	CHECK(snd_config_search(config, "pcm.mixer_input_raw.ipc_key_add_uid",
				&node) == 0);
	CHECK(node && snd_config_get_bool(node) == 1);
	CHECK(integer(config, "pcm.mixer_input_raw.ipc_perm", &permission) ==
	      0);
	CHECK(permission == 0600);
	CHECK(snd_config_search(config, "pcm.mixer_input_raw.ipc_gid", &node) <
	      0);

	/* no loopback, dmix or softvol chain */
	CHECK(snd_config_search(config, "pcm.mixer_mix", &node) < 0);
	CHECK(snd_config_search(config, "pcm.mixer_monitor", &node) < 0);
	CHECK(snd_config_search(config, "pcm.mixer_app1", &node) < 0);
	snd_config_delete(config);
	return check_finish("routing: default through mixer, per-user "
			    "capture, no loopback chain");
}
