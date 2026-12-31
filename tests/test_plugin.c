/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/engine.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/server.h"

#include <alsa/asoundlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PERIOD 480u
#define MICROPHONE 2500
#define CAPTURE_FRAMES (48000u * 6u)

static mg_server *server;
static atomic_bool stop_server;
static atomic_uint captured_frames;
static int16_t captured[2 * (size_t)CAPTURE_FRAMES];

static void nap(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};

	nanosleep(&t, NULL);
}

/* The daemon without a sound card: one 10 ms period at a time, recording
 * what it plays. */
static void *serve(void *unused)
{
	int16_t block[2 * (size_t)PERIOD];

	(void)unused;
	while (!atomic_load(&stop_server)) {
		bool running;
		unsigned int n;

		mg_server_service(server);
		/* the microphone: a constant, for whoever is recording */
		if (mg_server_capturing(server) > 0) {
			int16_t mic[2 * (size_t)PERIOD];

			for (size_t i = 0; i < 2 * (size_t)PERIOD; i++)
				mic[i] = MICROPHONE;
			mg_server_capture_feed(server, mic, PERIOD);
		}
		running = mg_server_running(server) > 0;
		mg_server_mix(server, 0, block, PERIOD);
		n = atomic_load(&captured_frames);
		if (running && n + PERIOD <= CAPTURE_FRAMES) {
			memcpy(captured + 2 * (size_t)n, block, sizeof(block));
			atomic_store(&captured_frames, n + PERIOD);
		}
		nap(10);
	}
	return NULL;
}

static mg_msg list(int fd)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_LIST};
	mg_msg reply = {0};
	int memory = -1;

	CHECK(mg_proto_send(fd, &request, -1) == 0);
	CHECK(mg_proto_recv(fd, &reply, &memory) == 0);
	CHECK(reply.type == MG_MSG_STATE);
	return reply;
}

static void write_constant(snd_pcm_t *pcm, int16_t value, unsigned int frames)
{
	int16_t block[2 * (size_t)PERIOD];

	for (size_t i = 0; i < 2 * (size_t)PERIOD; i++)
		block[i] = value;
	for (unsigned int done = 0; done < frames;) {
		unsigned int n =
		    frames - done > PERIOD ? PERIOD : frames - done;
		snd_pcm_sframes_t written = snd_pcm_writei(pcm, block, n);

		if (written < 0)
			written = snd_pcm_recover(pcm, (int)written, 1);
		CHECK(written >= 0);
		if (written < 0)
			return;
		done += n;
	}
}

static void write_config(const char *dir, const char *plugin,
			 const char *socket_path, const char *config)
{
	FILE *f = fopen(config, "w");

	CHECK(f != NULL);
	if (!f)
		return;
	fprintf(f,
		"</usr/share/alsa/alsa.conf>\n"
		"pcm_type.mixer { lib \"%s\" }\n"
		"pcm.pm_test { type mixer server \"%s\" }\n"
		"pcm.pm_plug { type plug slave.pcm \"pm_test\" }\n"
		"pcm.pm_bad { type mixer server \"%s/missing.sock\" }\n",
		plugin, socket_path, dir);
	fclose(f);
	setenv("ALSA_CONFIG_PATH", config, 1);
}

static void set_volume(int control, const char *id, int percent)
{
	mg_msg set = {.version = MG_PROTO_VERSION,
		      .type = MG_MSG_SET,
		      .u.set = {"", percent, -1}};
	mg_msg reply = {0};
	int memory = -1;

	snprintf(set.u.set.id, sizeof(set.u.set.id), "%s", id);
	CHECK(mg_proto_send(control, &set, -1) == 0);
	CHECK(mg_proto_recv(control, &reply, &memory) == 0);
	CHECK(reply.type == MG_MSG_OK);
}

/* Lowering the volume while it plays takes effect on the audio after. */
static void test_live_volume(snd_pcm_t *pcm, int control, const char *id)
{
	int16_t quiet =
	    (int16_t)(6000.0 * mg_gain_from_percent(50) / MG_GAIN_UNITY);
	unsigned int loud_frames = 0;
	unsigned int quiet_frames = 0;
	unsigned int total;

	write_constant(pcm, 6000, 14400);
	set_volume(control, id, 50);
	write_constant(pcm, 6000, 14400);
	CHECK(snd_pcm_drain(pcm) == 0);
	nap(100);
	total = atomic_load(&captured_frames);
	for (unsigned int i = 0; i < total; i++) {
		int16_t v = captured[2 * (size_t)i];

		if (v == 6000)
			loud_frames++;
		else if (abs(v - quiet) <= 2)
			quiet_frames++;
		CHECK(abs(v) <= 6000);
	}
	/* the 200 ms already queued plays at the old volume */
	CHECK(loud_frames >= 4000 && quiet_frames >= 20000);
}

/* Through plug, a mono 44.1 kHz stream is converted to what the daemon plays;
 * the new stream has the same id, so it comes back at the volume set before. */
static void test_plug(void)
{
	snd_pcm_t *pcm = NULL;
	int16_t mono[4410];
	unsigned int before = atomic_load(&captured_frames);
	int16_t peak = 0;
	int16_t remembered =
	    (int16_t)(5000.0 * mg_gain_from_percent(50) / MG_GAIN_UNITY);

	CHECK(snd_pcm_open(&pcm, "pm_plug", SND_PCM_STREAM_PLAYBACK, 0) == 0);
	if (!pcm)
		return;
	CHECK(snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
				 SND_PCM_ACCESS_RW_INTERLEAVED, 1, 44100, 1,
				 200000) == 0);
	for (size_t i = 0; i < 4410; i++)
		mono[i] = 5000;
	for (size_t done = 0; done < 4410;) {
		snd_pcm_sframes_t n =
		    snd_pcm_writei(pcm, mono + done, 4410 - done);

		if (n < 0)
			n = snd_pcm_recover(pcm, (int)n, 1);
		CHECK(n >= 0);
		if (n < 0)
			break;
		done += (size_t)n;
	}
	CHECK(snd_pcm_drain(pcm) == 0);
	nap(100);
	snd_pcm_close(pcm);
	for (unsigned int i = before; i < atomic_load(&captured_frames); i++)
		if (captured[2 * (size_t)i] > peak)
			peak = captured[2 * (size_t)i];
	CHECK(abs(peak - remembered) <= 3);
}

/* Recording: what the daemon gives arrives in the application's buffer, in
 * the format asked for, and the stream is no player of the list. */
static void test_capture(int control)
{
	snd_pcm_t *pcm = NULL;
	int16_t frames[2 * 2400];
	snd_pcm_sframes_t n;
	size_t heard = 0;

	CHECK(snd_pcm_open(&pcm, "pm_test", SND_PCM_STREAM_CAPTURE, 0) == 0);
	if (!pcm)
		return;
	CHECK(snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
				 SND_PCM_ACCESS_RW_INTERLEAVED, 2, 48000, 1,
				 200000) == 0);
	CHECK(snd_pcm_start(pcm) == 0);
	for (int tries = 0; tries < 20 && heard < 2400; tries++) {
		n = snd_pcm_readi(pcm, frames + 2 * heard, 2400 - heard);
		if (n < 0)
			n = snd_pcm_recover(pcm, (int)n, 1);
		CHECK(n >= 0);
		if (n < 0)
			break;
		heard += (size_t)n;
	}
	CHECK(heard == 2400);
	for (size_t i = 0; i < 2 * heard; i++)
		CHECK(frames[i] == MICROPHONE);
	CHECK(list(control).u.state.count == 0);
	CHECK(snd_pcm_close(pcm) == 0);

	/* through plug, mono at 16 kHz */
	CHECK(snd_pcm_open(&pcm, "pm_plug", SND_PCM_STREAM_CAPTURE, 0) == 0);
	if (!pcm)
		return;
	CHECK(snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
				 SND_PCM_ACCESS_RW_INTERLEAVED, 1, 16000, 1,
				 200000) == 0);
	CHECK(snd_pcm_start(pcm) == 0);
	heard = 0;
	for (int tries = 0; tries < 20 && heard < 800; tries++) {
		n = snd_pcm_readi(pcm, frames + heard, 800 - heard);
		if (n < 0)
			n = snd_pcm_recover(pcm, (int)n, 1);
		CHECK(n >= 0);
		if (n < 0)
			break;
		heard += (size_t)n;
	}
	CHECK(heard == 800);
	/* the converter settles: the middle of the buffer is the constant */
	for (size_t i = 200; i < 800; i++)
		CHECK(abs(frames[i] - MICROPHONE) <= 3);
	CHECK(snd_pcm_close(pcm) == 0);
}

int main(int argc, char **argv)
{
	char dir[] = "/tmp/mg_plugin_XXXXXX";
	char socket_path[256];
	char config[300];
	char comm[32] = "";
	char id[MG_PROTO_ID_MAX];
	snd_pcm_t *pcm = NULL;
	pthread_t thread;
	mg_msg state;
	FILE *f;
	int listener;
	int control;

	if (argc != 2 || !mkdtemp(dir))
		return 2; /* path of the plugin library */
	snprintf(socket_path, sizeof(socket_path), "%s/daemon.sock", dir);
	snprintf(config, sizeof(config), "%s/alsa.conf", dir);
	write_config(dir, argv[1], socket_path, config);
	f = fopen("/proc/self/comm", "r");
	CHECK(f && fgets(comm, sizeof(comm), f));
	if (f)
		fclose(f);
	if (strchr(comm, '\n'))
		*strchr(comm, '\n') = '\0';
	listener = mg_proto_listen(socket_path);
	CHECK(listener >= 0);
	server = mg_server_create(listener);
	CHECK(pthread_create(&thread, NULL, serve, NULL) == 0);
	control = mg_proto_connect(socket_path);
	CHECK(control >= 0);

	CHECK(snd_pcm_open(&pcm, "pm_test", SND_PCM_STREAM_PLAYBACK, 0) == 0);
	CHECK(snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
				 SND_PCM_ACCESS_RW_INTERLEAVED, 2, 48000, 0,
				 200000) == 0);

	/* The player appears under its generated id once the stream is
	 * prepared. */
	state = list(control);
	snprintf(id, sizeof(id), "%s-1", comm);
	CHECK(state.u.state.count == 1);
	CHECK(strcmp(state.u.state.clients[0].id, id) == 0);
	CHECK(state.u.state.clients[0].pid == getpid());
	test_live_volume(pcm, control, id);

	/* Closing the stream releases the player. */
	CHECK(snd_pcm_close(pcm) == 0);
	nap(50);
	state = list(control);
	CHECK(state.u.state.count == 0);
	test_plug();
	test_capture(control);

	/* Without a daemon the stream cannot be prepared and the error reaches
	 * the application. */
	CHECK(snd_pcm_open(&pcm, "pm_bad", SND_PCM_STREAM_PLAYBACK, 0) == 0);
	CHECK(snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
				 SND_PCM_ACCESS_RW_INTERLEAVED, 2, 48000, 0,
				 200000) < 0);
	snd_pcm_close(pcm);

	atomic_store(&stop_server, true);
	pthread_join(thread, NULL);
	close(control);
	mg_server_destroy(server);
	snd_config_update_free_global();
	unlink(socket_path);
	unlink(config);
	rmdir(dir);
	return check_finish("ALSA plugin: stream, id, live volume, plug "
			    "conversion, remembered volume, recording, missing "
			    "daemon");
}
