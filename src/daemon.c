/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* mixer-daemon: mixes the players of the ALSA plugin into the sound card. */

#include "mixer_gpd/bluetooth.h"
#include "mixer_gpd/microphone.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/server.h"
#include "mixer_gpd/version.h"

#include <alsa/asoundlib.h>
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
#define IDLE_CLOSE_SECONDS 2
#define RETRY_SECONDS 1
#define PERIOD_MIN 64u
#define PERIOD_MAX 4096u
#define DEVICE_DEFAULT "plughw:CARD=chtrt5645,DEV=0"
#define BLUETOOTH_DEFAULT "bluetooth_out"
#define BLUETOOTH_BY_ADDRESS "mixer_bluetooth"
#define INPUT_DEFAULT "plughw:CARD=chtrt5645,DEV=0"
#define BLUETOOTH_INPUT_BY_ADDRESS "mixer_bluetooth_in"
#define TICK_MS 50 /* how often an application that records is looked at */
#define SHUTDOWN_SECONDS 2
#define PCM_NAME_MAX 96
#define BLUETOOTH_BACKOFF_SECONDS 5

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

static int open_output(snd_pcm_t **pcm, const char *device)
{
	int rc = snd_pcm_open(pcm, device, SND_PCM_STREAM_PLAYBACK, 0);

	if (rc >= 0)
		rc = snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE,
					SND_PCM_ACCESS_RW_INTERLEAVED, 2, RATE,
					1, 60000);
	if (rc < 0 && *pcm) {
		snd_pcm_close(*pcm);
		*pcm = NULL;
	}
	return rc;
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
	    ").\n",
	    f);
}

typedef struct {
	const char *card;	/* --device */
	const char *bluetooth;	/* --bluetooth-device */
	const char *by_address; /* --bluetooth-address-pcm */
	mg_bt *bt;		/* bluetooth-daemon; NULL with --no-bluetooth */
	bool failed;		/* the Bluetooth PCM could not be opened */
	double failed_at;
	char device[PCM_NAME_MAX]; /* the PCM of the device chosen */
} outputs;

/* A device that is connecting cannot be played on yet. */
static bool bluetooth_ready(const mg_bt *bt)
{
	for (size_t i = 0; i < mg_bt_count(bt); i++)
		if (mg_bt_device_at(bt, i)->state != MG_BT_CONNECTING)
			return true;
	return false;
}

/*
 * The PCM to play on. Automatic: the Bluetooth one while a device is ready.
 * The card when it is asked for. A device chosen by address: its own PCM while
 * it is ready. Whenever Bluetooth is wanted but cannot be used, or just failed
 * to open, the card.
 */
static const char *wanted_output(outputs *o, double now, int mode,
				 const char *address, bool *bluetooth)
{
	bool usable =
	    o->bt && mode != MG_OUTPUT_CARD &&
	    (!o->failed || now - o->failed_at > BLUETOOTH_BACKOFF_SECONDS);

	*bluetooth = false;
	if (usable && mode == MG_OUTPUT_DEVICE) {
		const mg_bt_device *device = mg_bt_find(o->bt, address);
		char text[MG_BT_ADDR_TEXT];

		if (device && device->state != MG_BT_CONNECTING &&
		    mg_bt_address_text(address, text, sizeof(text))) {
			snprintf(o->device, sizeof(o->device), "%s:\"%s\"",
				 o->by_address, text);
			*bluetooth = true;
			return o->device;
		}
		return o->card;
	}
	*bluetooth = usable && mode == MG_OUTPUT_AUTO && bluetooth_ready(o->bt);
	return *bluetooth ? o->bluetooth : o->card;
}

/* Waits for the next event when nothing is playing. */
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

/* Plays one period; the card is closed on a failure it cannot recover. */
static void play_period(mg_server *server, snd_pcm_t **pcm, int16_t *block,
			unsigned int period, double now, double *retry_at)
{
	snd_pcm_sframes_t written;

	mg_server_mix(server, 0, block, period);
	written = snd_pcm_writei(*pcm, block, period);
	if (written < 0)
		written = snd_pcm_recover(*pcm, (int)written, 1);
	if (written < 0 && written != -EINTR) {
		fprintf(stderr, "Output failed: %s\n",
			snd_strerror((int)written));
		snd_pcm_close(*pcm);
		*pcm = NULL;
		mg_server_set_output_open(server, false);
		*retry_at = now + RETRY_SECONDS;
	}
}

static void run(mg_server *server, outputs *o, mg_microphone *mic,
		unsigned int period)
{
	snd_pcm_t *pcm = NULL;
	char open_name[PCM_NAME_MAX] = "";
	char announced[PCM_NAME_MAX] = "";
	bool on_bluetooth = false;
	double idle_since = 0;
	double retry_at = 0;
	int16_t *block = calloc(2 * (size_t)period, sizeof(*block));

	if (!block)
		return;
	while (!stopping) {
		double now = seconds();
		char address[MG_PROTO_ADDR_MAX];
		bool bluetooth;
		const char *device;
		int mode;

		if (o->bt)
			mg_bt_poll(o->bt, mg_bt_now());
		mg_server_service(server);
		mg_microphone_service(mic, now);
		mode = mg_server_output(server, address);
		device = wanted_output(o, now, mode, address, &bluetooth);
		if (pcm && strcmp(open_name, device) != 0) {
			/* A device came or went: move to the other PCM at once.
			 */
			snd_pcm_drop(pcm);
			snd_pcm_close(pcm);
			pcm = NULL;
			mg_server_set_output_open(server, false);
			retry_at = 0;
		}
		if (mg_server_running(server)) {
			idle_since = now;
			if (!pcm && now >= retry_at) {
				int rc = open_output(&pcm, device);

				if (rc < 0) {
					fprintf(stderr, "Cannot open %s: %s\n",
						device, snd_strerror(rc));
					if (bluetooth) {
						/* the card takes over, at once
						 */
						o->failed = true;
						o->failed_at = now;
					} else {
						retry_at = now + RETRY_SECONDS;
					}
				} else {
					snprintf(open_name, sizeof(open_name),
						 "%s", device);
					on_bluetooth = bluetooth;
					if (strcmp(announced, device) != 0)
						fprintf(stderr, "Output: %s\n",
							device);
					snprintf(announced, sizeof(announced),
						 "%s", device);
					mg_server_set_output_open(server, true);
				}
			}
		} else if (pcm && now - idle_since > IDLE_CLOSE_SECONDS) {
			snd_pcm_drain(pcm);
			snd_pcm_close(pcm);
			pcm = NULL;
			mg_server_set_output_open(server, false);
		}
		if (pcm) {
			play_period(server, &pcm, block, period, now,
				    &retry_at);
			if (!pcm && on_bluetooth) {
				/* the device went away under the stream */
				o->failed = true;
				o->failed_at = now;
				retry_at = now;
			}
		} else if (mg_server_running(server)) {
			/* No sound card: play into the void at the real rate so
			 * that applications are never stuck. */
			struct timespec pause = {0,
						 (long)(1e9 * period / RATE)};

			mg_server_mix(server, 0, block, period);
			nanosleep(&pause, NULL);
		} else {
			wait_for_clients(server, mg_server_capturing(server)
						     ? TICK_MS
						     : 1000);
		}
	}
	if (pcm) {
		snd_pcm_drop(pcm);
		snd_pcm_close(pcm);
	}
	free(block);
}

/* Ends the thread of the microphone. False when ALSA holds it: nothing can
 * end it but the end of the process. */
static bool end_threads(mg_microphone *mic)
{
	double deadline = seconds() + SHUTDOWN_SECONDS;

	while (!mg_microphone_stop(mic)) {
		struct timespec pause = {0, 5000000L};

		if (seconds() > deadline)
			return false;
		nanosleep(&pause, NULL);
	}
	return true;
}

int main(int argc, char **argv)
{
	outputs o = {.card = DEVICE_DEFAULT,
		     .bluetooth = BLUETOOTH_DEFAULT,
		     .by_address = BLUETOOTH_BY_ADDRESS};
	mg_microphone_config input = {.card = INPUT_DEFAULT,
				      .by_address = BLUETOOTH_INPUT_BY_ADDRESS,
				      .rate = RATE};
	mg_microphone *mic;
	bool bluetooth = true;
	char path[256];
	const char *socket_path = mg_proto_path(path, sizeof(path));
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
			o.card = argv[++i];
		else if (!strcmp(argv[i], "--bluetooth-device") && i + 1 < argc)
			o.bluetooth = argv[++i];
		else if (!strcmp(argv[i], "--bluetooth-address-pcm") &&
			 i + 1 < argc)
			o.by_address = argv[++i];
		else if (!strcmp(argv[i], "--input-device") && i + 1 < argc)
			input.card = argv[++i];
		else if (!strcmp(argv[i], "--bluetooth-input-address-pcm") &&
			 i + 1 < argc)
			input.by_address = argv[++i];
		else if (!strcmp(argv[i], "--no-bluetooth"))
			bluetooth = false;
		else if (!strcmp(argv[i], "--socket") && i + 1 < argc)
			socket_path = argv[++i];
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
	o.bt = bluetooth ? mg_bt_create(NULL) : NULL;
	input.period = period;
	input.wake = wake;
	mic = mg_microphone_create(&input, server, o.bt);
	if (!mic)
		return 1;
	sigaction(SIGINT, &action, NULL);
	sigaction(SIGTERM, &action, NULL);
	signal(SIGPIPE, SIG_IGN);
	run(server, &o, mic, period);
	if (!end_threads(mic)) {
		fputs("A PCM does not close: leaving it\n", stderr);
		_exit(0);
	}
	mg_microphone_destroy(mic);
	mg_bt_destroy(o.bt);
	mg_server_destroy(server);
	return 0;
}
