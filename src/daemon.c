/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* mixer-daemon: mixes the players of the ALSA plugin into the sound card. */

#include "mixer_gpd/bluetooth.h"
#include "mixer_gpd/microphone.h"
#include "mixer_gpd/outputs.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/server.h"
#include "mixer_gpd/version.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#define RATE 48000u
#define PERIOD_MIN 64u
#define PERIOD_MAX 4096u
#define DEVICE_DEFAULT "plughw:CARD=chtrt5645,DEV=0"
#define BLUETOOTH_DEFAULT "bluetooth_out"
#define BLUETOOTH_BY_ADDRESS "mixer_bluetooth"
#define INPUT_DEFAULT "plughw:CARD=chtrt5645,DEV=0"
#define BLUETOOTH_INPUT_BY_ADDRESS "mixer_bluetooth_in"
#define TICK_MS 50	  /* with an application connected */
#define IDLE_TICK_MS 1000 /* without */
#define SHUTDOWN_SECONDS 2
#define SAVE_SECONDS 2 /* at least, between two writes of the choices */

static volatile sig_atomic_t stopping;
static int wake = -1; /* an eventfd: there is something to look at */

static void stop(int signal)
{
	int saved = errno;

	(void)signal;
	stopping = 1;
	eventfd_write(wake, 1);
	errno = saved;
}

static double seconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Integer value of text, or -1 when it is not a plain number. */
static long number(const char *text)
{
	char *end;
	long value;

	if (!text)
		return -1;
	value = strtol(text, &end, 10);
	return (end == text || *end) ? -1 : value;
}

/* Socket passed by systemd (socket activation), or -1. */
static int inherited_socket(void)
{
	const char *pid = getenv("LISTEN_PID");
	const char *fds = getenv("LISTEN_FDS");
	int fd = (number(pid) == getpid() && number(fds) >= 1) ? 3 : -1;

	unsetenv("LISTEN_PID");
	unsetenv("LISTEN_FDS");
	unsetenv("LISTEN_FDNAMES");
	return fd;
}

static void usage(FILE *f)
{
	fputs(
	    "mixer-daemon [--device PCM] [--bluetooth-device PCM] "
	    "[--bluetooth-address-pcm NAME]\n"
	    "                [--input-device PCM] "
	    "[--bluetooth-input-address-pcm NAME]\n"
	    "                [--no-bluetooth] [--socket PATH] "
	    "[--period FRAMES]\n"
	    "                [--state FILE]\n"
	    "Mixes the players of the mixer ALSA plugin into the sound "
	    "card, with a volume\n"
	    "and mute per player. Started by mixer-daemon.socket (systemd "
	    "system), or by hand.\n"
	    "Default PCM: " DEVICE_DEFAULT ", 48000 Hz S16_LE stereo.\n"
	    "While bluetooth-daemon reports an audio device that is ready, "
	    "it plays on\n"
	    "--bluetooth-device (default " BLUETOOTH_DEFAULT ") instead, and "
	    "goes back to the\n"
	    "card when the device goes; --no-bluetooth never looks.\n"
	    "With several devices, the default PCM gives way to the one of "
	    "the last ready.\n"
	    "A controller can choose the card, or one device, which is opened "
	    "as\n"
	    "NAME:\"AA:BB:CC:DD:EE:FF\" (default " BLUETOOTH_BY_ADDRESS ").\n"
	    "It records for the applications of the mixer ALSA plugin from "
	    "--input-device\n"
	    "(default " INPUT_DEFAULT ") or, when a controller chooses it, "
	    "from the microphone\n"
	    "of a device, opened as NAME:\"AA:BB:CC:DD:EE:FF\" with NAME "
	    "from\n"
	    "--bluetooth-input-address-pcm (default " BLUETOOTH_INPUT_BY_ADDRESS
	    ").\n"
	    "What the controllers choose is kept in --state FILE; without it, "
	    "until the\n"
	    "daemon stops.\n",
	    f);
}

/* Waits for the next event: a message, or a PCM that changed. */
static void wait_for_clients(mg_server *server, int timeout_ms)
{
	int fds[40];
	struct pollfd waits[41];
	unsigned int n = mg_server_descriptors(server, fds, 40);
	eventfd_t count;

	for (unsigned int i = 0; i < n; i++)
		waits[i] = (struct pollfd){fds[i], POLLIN, 0};
	waits[n] = (struct pollfd){wake, POLLIN, 0};
	if (poll(waits, n + 1, timeout_ms) > 0 && waits[n].revents)
		eventfd_read(wake, &count);
}

static void save(mg_server *server, const char *state)
{
	int rc = mg_server_save(server, state);

	if (rc < 0)
		fprintf(stderr, "Cannot write %s: %s\n", state, strerror(-rc));
}

/*
 * This thread answers the applications and the controllers and decides; the
 * outputs and the microphone are played and recorded by threads of their own,
 * so that ALSA never makes it wait.
 */
static void run(mg_server *server, mg_bt *bt, mg_outputs *outputs,
		mg_microphone *mic, const char *state)
{
	double saved = seconds() - SAVE_SECONDS;

	while (!stopping) {
		mg_server_player player;
		double now = seconds();
		bool busy;

		if (bt)
			mg_bt_poll(bt, mg_bt_now());
		mg_server_service(server);
		mg_microphone_service(mic, now);
		mg_outputs_service(outputs, now);
		/* a volume key that repeats is not written each time */
		if (state && mg_server_unsaved(server) &&
		    now - saved >= SAVE_SECONDS) {
			save(server, state);
			saved = now;
		}
		/* applications start and stop without a message */
		busy = mg_server_players(server, &player, 1) > 0 ||
		       mg_server_capturing(server) > 0;
		wait_for_clients(server, busy ? TICK_MS : IDLE_TICK_MS);
	}
}

/* Ends the threads of the PCMs. False when ALSA holds one: nothing can end it
 * but the end of the process. */
static bool end_threads(mg_outputs *outputs, mg_microphone *mic)
{
	double deadline = seconds() + SHUTDOWN_SECONDS;

	for (;;) {
		struct timespec pause = {0, 5000000L};
		bool ended = mg_outputs_stop(outputs);

		if (mg_microphone_stop(mic) && ended)
			return true;
		if (seconds() > deadline)
			return false;
		nanosleep(&pause, NULL);
	}
}

int main(int argc, char **argv)
{
	mg_outputs_config output = {.card = DEVICE_DEFAULT,
				    .bluetooth = BLUETOOTH_DEFAULT,
				    .by_address = BLUETOOTH_BY_ADDRESS,
				    .rate = RATE};
	mg_microphone_config input = {.card = INPUT_DEFAULT,
				      .by_address = BLUETOOTH_INPUT_BY_ADDRESS,
				      .rate = RATE};
	mg_outputs *outputs;
	mg_microphone *mic;
	mg_bt *bt;
	bool bluetooth = true;
	char path[256];
	const char *socket_path = mg_proto_path(path, sizeof(path));
	const char *state = NULL;
	unsigned int period = 480;
	struct sigaction action = {.sa_handler = stop};
	mg_server *server;
	int listener;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help")) {
			usage(stdout);
			return 0;
		}
		if (!strcmp(argv[i], "--version")) {
			puts("mixer-daemon " MIXER_VERSION);
			return 0;
		}
		if (!strcmp(argv[i], "--device") && i + 1 < argc)
			output.card = argv[++i];
		else if (!strcmp(argv[i], "--bluetooth-device") && i + 1 < argc)
			output.bluetooth = argv[++i];
		else if (!strcmp(argv[i], "--bluetooth-address-pcm") &&
			 i + 1 < argc)
			output.by_address = argv[++i];
		else if (!strcmp(argv[i], "--input-device") && i + 1 < argc)
			input.card = argv[++i];
		else if (!strcmp(argv[i], "--bluetooth-input-address-pcm") &&
			 i + 1 < argc)
			input.by_address = argv[++i];
		else if (!strcmp(argv[i], "--no-bluetooth"))
			bluetooth = false;
		else if (!strcmp(argv[i], "--socket") && i + 1 < argc)
			socket_path = argv[++i];
		else if (!strcmp(argv[i], "--state") && i + 1 < argc)
			state = argv[++i];
		else if (!strcmp(argv[i], "--period") && i + 1 < argc)
			period = (unsigned int)number(argv[++i]);
		else {
			fputs("Invalid arguments; use --help\n", stderr);
			return 2;
		}
	}
	if (period < PERIOD_MIN || period > PERIOD_MAX) {
		fputs("--period must be 64 to 4096 frames\n", stderr);
		return 2;
	}
	listener = inherited_socket();
	if (listener < 0)
		listener =
		    socket_path ? mg_proto_listen(socket_path) : -ENAMETOOLONG;
	if (listener < 0) {
		fprintf(stderr, "Cannot listen on %s: %s\n",
			socket_path ? socket_path : "(path too long)",
			strerror(-listener));
		return 1;
	}
	server = mg_server_create(listener);
	wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (!server || wake < 0)
		return 1;
	if (state) {
		int rc = mg_server_load(server, state);

		if (rc < 0) {
			fprintf(stderr,
				"Cannot read %s: %s; leaving it as it is\n",
				state, strerror(-rc));
			state = NULL;
		}
	}
	bt = bluetooth ? mg_bt_create(NULL) : NULL;
	output.any_device = !strcmp(output.bluetooth, BLUETOOTH_DEFAULT);
	output.period = input.period = period;
	output.wake = input.wake = wake;
	outputs = mg_outputs_create(&output, server, bt);
	mic = mg_microphone_create(&input, server, bt);
	if (!outputs || !mic)
		return 1;
	sigaction(SIGINT, &action, NULL);
	sigaction(SIGTERM, &action, NULL);
	signal(SIGPIPE, SIG_IGN);
	run(server, bt, outputs, mic, state);
	if (state && mg_server_unsaved(server))
		save(server, state);
	if (!end_threads(outputs, mic)) {
		fputs("A PCM does not close: leaving it\n", stderr);
		_exit(0);
	}
	mg_outputs_destroy(outputs);
	mg_microphone_destroy(mic);
	mg_bt_destroy(bt);
	mg_server_destroy(server);
	return 0;
}
