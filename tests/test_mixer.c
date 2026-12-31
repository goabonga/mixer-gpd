/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/mixer.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

static void test_outputs_and_inputs(mg_mixer *m)
{
	mg_control c;

	CHECK(mg_count(m) == 18);
	CHECK(mg_read(m, 0, &c) == 0 && c.percent == 50 && !c.muted);
	CHECK(mg_change(m, 0, 100, false) == 0);
	CHECK(mg_read(m, 0, &c) == 0 && c.percent == 100);
	CHECK(mg_change(m, 0, -100, false) == 0);
	CHECK(mg_read(m, 0, &c) == 0 && c.percent == 0);
	CHECK(mg_change(m, 0, 0, true) == 0);
	CHECK(mg_read(m, 0, &c) == 0 && c.muted);
	CHECK(mg_change(m, 0, 0, true) == 0);
	CHECK(mg_read(m, 0, &c) == 0 && !c.muted);

	/* controls without a volume or without a switch refuse the action */
	CHECK(mg_change(m, 1, 5, false) < 0);
	CHECK(mg_change(m, 3, 0, true) < 0);
	CHECK(mg_read(m, 18, &c) < 0 && mg_change(m, 18, 5, false) < 0);

	CHECK(mg_read(m, 4, &c) == 0 && c.direction == MG_INPUT);
	CHECK(mg_change(m, 4, 5, false) == 0);
	CHECK(mg_read(m, 4, &c) == 0 && c.percent == 55);
	CHECK(mg_read(m, 0, &c) == 0 && c.direction == MG_OUTPUT);
	CHECK(c.percent == 0);
	CHECK(mg_change(m, 4, 0, true) == 0);
	CHECK(mg_read(m, 4, &c) == 0 && c.muted);
}

/* The players of the daemon come after the controls of the card and the
 * Bluetooth devices. */
static void test_players(mg_mixer *m)
{
	mg_control c;
	double rms = 0;
	double peak = 0;
	bool clipped = false;

	CHECK(mg_read(m, 10, &c) == 0 && strcmp(c.name, "mpg123-1") == 0);
	CHECK(c.direction == MG_APP && c.percent == 100 && c.switch_available);
	CHECK(mg_change(m, 10, -30, false) == 0);
	CHECK(mg_read(m, 10, &c) == 0 && c.percent == 70);
	CHECK(mg_change(m, 10, 0, true) == 0);
	CHECK(mg_read(m, 10, &c) == 0 && c.muted && c.percent == 70);
	CHECK(mg_change(m, 10, 0, true) == 0);
	CHECK(mg_read(m, 10, &c) == 0 && !c.muted);
	CHECK(mg_read(m, 11, &c) == 0 && strcmp(c.name, "mpg123-2") == 0);
	CHECK(c.percent == 100);
	/* the demo has players with other volumes, and one muted */
	CHECK(mg_read(m, 12, &c) == 0 && strcmp(c.name, "firefox-1") == 0);
	CHECK(c.percent == 80 && !c.muted);
	CHECK(mg_read(m, 15, &c) == 0 && strcmp(c.name, "vlc-1") == 0);
	CHECK(c.muted);
	CHECK(mg_read(m, 17, &c) == 0 && strcmp(c.name, "aplay-1") == 0);
	CHECK(mg_output_level(m, &rms, &peak, &clipped));
	CHECK(rms == -60 && !clipped);
}

/* The Bluetooth devices come after the controls of the card. */
static void test_bluetooth(mg_mixer *m)
{
	mg_control c;

	CHECK(mg_read(m, 8, &c) == 0);
	CHECK(strcmp(c.name, "Bluetooth Demo Headset") == 0);
	CHECK(c.direction == MG_OUTPUT && c.volume_available &&
	      c.switch_available);
	CHECK(c.percent == 40 && !c.muted && strcmp(c.status, "PLAYING") == 0);
	CHECK(mg_read(m, 9, &c) == 0);
	CHECK(strcmp(c.name, "Bluetooth Demo Speaker") == 0);
	CHECK(c.percent == 70 && strcmp(c.status, "READY") == 0);
	/* the controls of the card and the players have no status */
	CHECK(mg_read(m, 0, &c) == 0 && c.status == NULL);
	CHECK(mg_read(m, 10, &c) == 0 && c.status == NULL);

	/* steps, and the ends of the range */
	CHECK(mg_change(m, 8, 5, false) == 0);
	CHECK(mg_read(m, 8, &c) == 0 && c.percent == 45);
	CHECK(mg_change(m, 8, -100, false) == 0);
	CHECK(mg_read(m, 8, &c) == 0 && c.percent == 0 && c.muted);
	CHECK(mg_change(m, 8, 100, false) == 0);
	CHECK(mg_read(m, 8, &c) == 0 && c.percent == 100 && !c.muted);
	CHECK(mg_change(m, 8, 5, false) == 0); /* already at the top */
	CHECK(mg_read(m, 8, &c) == 0 && c.percent == 100);
	CHECK(mg_change(m, 8, 101, false) == -EINVAL);
	CHECK(mg_change(m, 8, -101, false) == -EINVAL);

	/* a device set to 0 by hand that was never muted comes back at half */
	CHECK(mg_change(m, 9, -100, false) == 0);
	CHECK(mg_change(m, 9, 0, true) == 0);
	CHECK(mg_read(m, 9, &c) == 0 && c.percent == 50 && !c.muted);
	CHECK(mg_change(m, 9, 20, false) == 0);

	/* muting sets 0 and unmuting gives the volume back */
	CHECK(mg_change(m, 9, 0, true) == 0);
	CHECK(mg_read(m, 9, &c) == 0 && c.percent == 0 && c.muted);
	CHECK(mg_change(m, 9, 0, true) == 0);
	CHECK(mg_read(m, 9, &c) == 0 && c.percent == 70 && !c.muted);
	/* each device remembers its own volume */
	CHECK(mg_change(m, 8, -40, false) == 0);
	CHECK(mg_change(m, 8, 0, true) == 0);
	CHECK(mg_change(m, 9, 0, true) == 0);
	CHECK(mg_change(m, 8, 0, true) == 0);
	CHECK(mg_read(m, 8, &c) == 0 && c.percent == 60);
	CHECK(mg_change(m, 9, 0, true) == 0);
	CHECK(mg_read(m, 9, &c) == 0 && c.percent == 70);
}

static void test_volume_math(void)
{
	/* DAC1: 88 steps, one is 1.15 %; a 1 % step moves by exactly one step,
	 * up and down, and stops at the ends. */
	for (long v = 0; v <= 87; v++) {
		if (v < 87)
			CHECK(mg_volume_target(0, 87, v, 1) == v + 1);
		if (v > 0)
			CHECK(mg_volume_target(0, 87, v, -1) == v - 1);
	}
	CHECK(mg_volume_target(0, 87, 87, 1) == 87);
	CHECK(mg_volume_target(0, 87, 0, -1) == 0);
	CHECK(mg_volume_target(0, 87, 50, 0) == 50);
	CHECK(mg_volume_target(0, 87, 10, 100) == 87);
	CHECK(mg_volume_target(0, 87, 10, -100) == 0);
	CHECK(mg_volume_target(0, 100, 50, 5) == 55);
	CHECK(mg_volume_target(0, 87, 40, 5) >= 44);
	CHECK(mg_volume_target(0, 0, 0, 5) == 0);
	/* one step below the top of DAC1 reads 99 % (amixer says 99) */
	CHECK(mg_volume_percent(0, 87, 87) == 100);
	CHECK(mg_volume_percent(0, 87, 86) == 99);
	CHECK(mg_volume_percent(0, 87, 0) == 0);
	CHECK(mg_volume_percent(0, 0, 0) == 0);
}

static void test_input_choice(mg_mixer *m)
{
	char label[MG_OUTPUT_LABEL_MAX];

	/* the microphone of the card until a choice is made, then each device
	 */
	CHECK(mg_input_label(m, label, sizeof(label)) == 0);
	CHECK(strcmp(label, "Card") == 0);
	CHECK(mg_input_next(m) == 0);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Headset") == 0);
	CHECK(mg_input_next(m) == 0);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Speaker") == 0);
	CHECK(mg_input_next(m) == 0);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Card") == 0);

	CHECK(mg_input_set(m, "bluetooth demo headset") == 0);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Headset") == 0);
	CHECK(mg_input_set(m, "AABBCCDDEEFF01") == 0);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Speaker") == 0);
	CHECK(mg_input_set(m, "CARD") == 0);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Card") == 0);
	/* "auto" is for the output only; an unknown device changes nothing */
	CHECK(mg_input_set(m, "auto") == -ENOENT);
	CHECK(mg_input_set(m, "Nope") == -ENOENT);
	CHECK(mg_input_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Card") == 0);
	/* the output is a choice of its own */
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Auto") == 0);
}

static void test_output_choice(mg_mixer *m)
{
	char label[MG_OUTPUT_LABEL_MAX];

	/* the daemon plays by itself until a choice is made */
	CHECK(mg_output_label(m, label, sizeof(label)) == 0);
	CHECK(strcmp(label, "Auto") == 0);

	/* the next choice: the card, each device, then automatic again */
	CHECK(mg_output_next(m) == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Card") == 0);
	CHECK(mg_output_next(m) == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Headset") == 0);
	CHECK(mg_output_next(m) == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Speaker") == 0);
	CHECK(mg_output_next(m) == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Auto") == 0);

	/* by name: case does not matter, "Bluetooth " is optional, and the
	 * address works */
	CHECK(mg_output_set(m, "CARD") == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Card") == 0);
	CHECK(mg_output_set(m, "demo speaker") == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Speaker") == 0);
	CHECK(mg_output_set(m, "Bluetooth Demo Headset") == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Headset") == 0);
	CHECK(mg_output_set(m, "AABBCCDDEEFF01") == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Demo Speaker") == 0);
	CHECK(mg_output_set(m, "auto") == 0);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Auto") == 0);

	/* a device that is not there changes nothing */
	CHECK(mg_output_set(m, "Nope") == -ENOENT);
	CHECK(mg_output_set(m, "") == -ENOENT);
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Auto") == 0);
}

/* The label of the output of the control at index is text. */
static bool app_plays_on(const mg_mixer *m, size_t index, const char *text)
{
	char label[MG_OUTPUT_LABEL_MAX];

	return mg_app_output_label(m, index, label, sizeof(label)) == 0 &&
	       strcmp(label, text) == 0;
}

static void test_app_output(mg_mixer *m)
{
	enum { APP = 10 }; /* after the controls of the card and two devices */
	mg_app_output outputs[MG_APP_OUTPUTS_MAX];
	char label[MG_OUTPUT_LABEL_MAX];
	size_t chosen = 9;

	CHECK(mg_app_outputs(m, APP, outputs, &chosen) == 4 && chosen == 0);
	CHECK(strcmp(outputs[0].label, "Default") == 0 &&
	      strcmp(outputs[1].label, "Card") == 0 &&
	      strcmp(outputs[2].label, "Demo Headset") == 0 &&
	      strcmp(outputs[3].label, "Demo Speaker") == 0);
	/* each of them can be chosen, for that application only */
	for (size_t i = 4; i-- > 0;) {
		CHECK(mg_app_output_set(m, APP, outputs[i].what) == 0);
		CHECK(app_plays_on(m, APP, outputs[i].label));
		CHECK(mg_app_outputs(m, APP, outputs, &chosen) == 4 &&
		      chosen == i);
		CHECK(app_plays_on(m, APP + 1, "Default"));
	}
	CHECK(mg_output_label(m, label, sizeof(label)) == 0 &&
	      strcmp(label, "Auto") == 0);
	CHECK(mg_app_output_set(m, APP, "auto") == -ENOENT);
	/* the controls of the card and the devices have none */
	CHECK(mg_app_output_set(m, 0, "card") == -ENOTSUP);
	CHECK(mg_app_outputs(m, APP - 1, outputs, &chosen) == 0);
	CHECK(mg_app_outputs(m, mg_count(m), outputs, &chosen) == 0);
}

int main(void)
{
	mg_mixer *m = NULL;

	CHECK(mg_open(&m, "ignored", true) == 0);
	if (m) {
		test_outputs_and_inputs(m);
		test_bluetooth(m);
		test_output_choice(m);
		test_input_choice(m);
		test_players(m);
		test_app_output(m);
		CHECK(mg_refresh(m) == 0);
	}
	mg_close(m);
	mg_close(NULL);
	test_volume_math();
	return check_finish("mixer: demo, clamping, mute, bluetooth, output, "
			    "input, players and volume math");
}
