/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* mixer-daemon: mixes the players of the ALSA plugin into the sound card. */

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
#include <time.h>
#include <unistd.h>

#define RATE 48000u
#define IDLE_CLOSE_SECONDS 2
#define RETRY_SECONDS 1
#define PERIOD_MIN 64u
#define PERIOD_MAX 4096u
#define DEVICE_DEFAULT "plughw:CARD=chtrt5645,DEV=0"

static volatile sig_atomic_t stopping;

static void stop(int signal)
{
	(void)signal;
	stopping = 1;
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
	fputs("mixer-daemon [--device PCM] [--socket PATH] [--period FRAMES]\n"
	      "Mixes the players of the mixer ALSA plugin into the sound "
	      "card, with a volume\n"
	      "and mute per player. Started by mixer-daemon.socket (systemd "
	      "system), or by hand.\n"
	      "Default PCM: " DEVICE_DEFAULT ", 48000 Hz S16_LE stereo.\n",
	      f);
}

/* Waits for the next event when nothing is playing. */
static void wait_for_clients(mg_server *server)
{
	int fds[40];
	struct pollfd waits[40];
	unsigned int n = mg_server_descriptors(server, fds, 40);

	for (unsigned int i = 0; i < n; i++)
		waits[i] = (struct pollfd){fds[i], POLLIN, 0};
	poll(waits, n, 1000);
}

/* Plays one period; the card is closed on a failure it cannot recover. */
static void play_period(mg_server *server, snd_pcm_t **pcm, int16_t *block,
			unsigned int period, double now, double *retry_at)
{
	snd_pcm_sframes_t written;

	mg_server_mix(server, block, period);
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

static void run(mg_server *server, const char *device, unsigned int period)
{
	snd_pcm_t *pcm = NULL;
	double idle_since = 0;
	double retry_at = 0;
	int16_t *block = calloc(2 * (size_t)period, sizeof(*block));

	if (!block)
		return;
	while (!stopping) {
		double now = seconds();

		mg_server_service(server);
		if (mg_server_running(server)) {
			idle_since = now;
			if (!pcm && now >= retry_at) {
				int rc = open_output(&pcm, device);

				if (rc < 0) {
					fprintf(stderr, "Cannot open %s: %s\n",
						device, snd_strerror(rc));
					retry_at = now + RETRY_SECONDS;
				} else {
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
		} else if (mg_server_running(server)) {
			/* No sound card: play into the void at the real rate so
			 * that applications are never stuck. */
			struct timespec pause = {0,
						 (long)(1e9 * period / RATE)};

			mg_server_mix(server, block, period);
			nanosleep(&pause, NULL);
		} else {
			wait_for_clients(server);
		}
	}
	if (pcm) {
		snd_pcm_drop(pcm);
		snd_pcm_close(pcm);
	}
	free(block);
}

int main(int argc, char **argv)
{
	const char *device = DEVICE_DEFAULT;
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
			device = argv[++i];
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
	if (!server)
		return 1;
	sigaction(SIGINT, &action, NULL);
	sigaction(SIGTERM, &action, NULL);
	signal(SIGPIPE, SIG_IGN);
	run(server, device, period);
	mg_server_destroy(server);
	return 0;
}
