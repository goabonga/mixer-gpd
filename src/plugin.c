/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* ALSA PCM plugin "mixer": plays and records through mixer-daemon. */

#include "mixer_gpd/proto.h"
#include "mixer_gpd/ring.h"

#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define DRAIN_LIMIT_MS 3000

typedef struct {
	snd_pcm_ioplug_t io;
	bool capture; /* the daemon fills the ring and the application reads it
		       */
	char path[256];
	mg_ring *ring;
	size_t size;
	bool gone;
	pthread_t pump;
	bool pumping;
	atomic_bool stop_pump;
	/* frames moved from the application's buffer to the ring */
	_Atomic uint64_t copied;
} mixer;

static void nap_ms(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};

	nanosleep(&t, NULL);
}

/*
 * io.poll_fd keeps one descriptor number for the life of the PCM: the socket
 * of a stream is dup'ed over it, so applications never see it change.
 */
static void stop_pump(mixer *pm)
{
	if (!pm->pumping)
		return;
	atomic_store(&pm->stop_pump, true);
	pthread_join(pm->pump, NULL);
	pm->pumping = false;
}

/*
 * The application writes through the pseudo mmap area ioplug provides (which
 * is what the rate and channel conversions of plug need); nothing tells us
 * when it commits, so this thread moves what was committed into the ring.
 */
static void *pump(void *context)
{
	mixer *pm = context;
	snd_pcm_ioplug_t *io = &pm->io;

	while (!atomic_load(&pm->stop_pump)) {
		const snd_pcm_channel_area_t *area =
		    snd_pcm_ioplug_mmap_areas(io);
		uint64_t appl =
		    __atomic_load_n(&io->appl_ptr, __ATOMIC_ACQUIRE);
		uint64_t copied = atomic_load(&pm->copied);

		if (area && appl > copied) {
			const int16_t *base =
			    (const int16_t *)((const char *)area->addr +
					      area->first / 8);
			uint32_t frames = (uint32_t)io->buffer_size;
			uint32_t start = (uint32_t)(copied % frames);
			uint64_t pending = appl - copied;
			uint32_t chunk = frames - start < pending
					     ? frames - start
					     : (uint32_t)pending;
			uint32_t moved = mg_ring_write(
			    pm->ring, base + 2 * (size_t)start, chunk);

			if (moved == chunk && pending > chunk)
				moved +=
				    mg_ring_write(pm->ring, base,
						  (uint32_t)(pending - chunk));
			atomic_store(&pm->copied, copied + moved);
		}
		nap_ms(2);
	}
	return NULL;
}

static void disconnect(mixer *pm)
{
	stop_pump(pm);
	if (pm->ring) {
		munmap(pm->ring, pm->size);
		pm->ring = NULL;
	}
	/* the daemon drops the player */
	shutdown(pm->io.poll_fd, SHUT_RDWR);
}

static void check_peer(mixer *pm)
{
	mg_msg message;
	ssize_t n;

	/* ticks carry nothing */
	while ((n = recv(pm->io.poll_fd, &message, sizeof(message),
			 MSG_DONTWAIT)) > 0)
		;
	if (n == 0 && pm->ring)
		pm->gone = true;
}

/* Maps the ring the daemon created for this stream. */
static int map_ring(mixer *pm, int memory, uint32_t frames)
{
	size_t size = mg_ring_bytes(frames);
	void *mapping =
	    mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memory, 0);

	if (mapping == MAP_FAILED)
		return -errno;
	pm->ring = mg_ring_attach(mapping, size);
	if (!pm->ring || pm->ring->frames != pm->io.buffer_size) {
		munmap(mapping, size);
		pm->ring = NULL;
		return -EPROTO;
	}
	pm->size = size;
	return 0;
}

/* Asks the daemon for a ring; returns the connected socket or -errno. */
static int request_ring(mixer *pm)
{
	mg_msg request = {.version = MG_PROTO_VERSION,
			  .type = pm->capture ? MG_MSG_CAPTURE : MG_MSG_PLAY,
			  .u.play = {(uint32_t)pm->io.buffer_size}};
	mg_msg reply;
	int memory = -1;
	int sock = mg_proto_connect(pm->path);
	int rc;

	if (sock < 0)
		return sock;
	rc = mg_proto_send(sock, &request, -1);
	if (rc == 0)
		rc = mg_proto_recv(sock, &reply, &memory);
	if (rc == 0 && reply.type != MG_MSG_ACCEPT)
		rc = reply.type == MG_MSG_REFUSE ? -reply.u.refuse.error
						 : -EPROTO;
	if (rc == 0)
		rc = map_ring(pm, memory, reply.u.accept.frames);
	if (memory >= 0)
		close(memory);
	if (rc < 0) {
		close(sock);
		return rc;
	}
	return sock;
}

static void release_ring(mixer *pm)
{
	munmap(pm->ring, pm->size);
	pm->ring = NULL;
}

static int connect_stream(mixer *pm)
{
	int sock;

	disconnect(pm);
	pm->gone = false;
	atomic_store(&pm->copied, 0);
	sock = request_ring(pm);
	if (sock < 0)
		return sock;
	if (dup3(sock, pm->io.poll_fd, O_CLOEXEC) < 0) {
		int rc = -errno;

		release_ring(pm);
		close(sock);
		return rc;
	}
	close(sock);
	if (pm->capture)
		return 0; /* nothing to copy: the application reads the ring */
	atomic_store(&pm->stop_pump, false);
	if (pthread_create(&pm->pump, NULL, pump, pm) != 0) {
		release_ring(pm);
		return -EAGAIN;
	}
	pm->pumping = true;
	return 0;
}

static int px_prepare(snd_pcm_ioplug_t *io)
{
	return connect_stream(io->private_data);
}

static int px_start(snd_pcm_ioplug_t *io)
{
	mixer *pm = io->private_data;

	if (!pm->ring || pm->gone)
		return -ENODEV;
	atomic_store(&pm->ring->running, 1);
	return 0;
}

static int px_stop(snd_pcm_ioplug_t *io)
{
	mixer *pm = io->private_data;

	if (pm->ring)
		atomic_store(&pm->ring->running, 0);
	return 0;
}

static snd_pcm_sframes_t px_pointer(snd_pcm_ioplug_t *io)
{
	mixer *pm = io->private_data;

	if (!pm->ring)
		return 0;
	check_peer(pm);
	return pm->gone ? -ENODEV
			: (snd_pcm_sframes_t)mg_ring_position(pm->ring);
}

/* Recording: the position is how much the daemon wrote, wrapped. */
static snd_pcm_sframes_t px_capture_pointer(snd_pcm_ioplug_t *io)
{
	mixer *pm = io->private_data;

	if (!pm->ring)
		return 0;
	check_peer(pm);
	return pm->gone ? -ENODEV
			: (snd_pcm_sframes_t)(atomic_load(&pm->ring->written) %
					      io->buffer_size);
}

/* Recording: copies what the daemon wrote into the application's buffer. */
static snd_pcm_sframes_t px_transfer(snd_pcm_ioplug_t *io,
				     const snd_pcm_channel_area_t *areas,
				     snd_pcm_uframes_t offset,
				     snd_pcm_uframes_t size)
{
	mixer *pm = io->private_data;
	int16_t *destination =
	    (int16_t *)((char *)areas->addr +
			(areas->first + areas->step * offset) / 8);
	uint32_t got;

	if (!pm->ring || pm->gone)
		return -ENODEV;
	got = mg_ring_read(pm->ring, destination, (uint32_t)size);
	if (got < size)
		memset(destination + 2 * (size_t)got, 0,
		       (size - got) * MG_RING_FRAME_BYTES);
	return (snd_pcm_sframes_t)size;
}

static int px_drain(snd_pcm_ioplug_t *io)
{
	mixer *pm = io->private_data;

	/* A stream shorter than its start threshold was never started: play
	 * what is queued. */
	if (pm->ring && !pm->gone)
		atomic_store(&pm->ring->running, 1);
	for (int waited = 0;
	     pm->ring && !pm->gone && atomic_load(&pm->ring->running) &&
	     waited < DRAIN_LIMIT_MS;
	     waited += 2) {
		if (__atomic_load_n(&io->appl_ptr, __ATOMIC_ACQUIRE) <=
			atomic_load(&pm->copied) &&
		    !mg_ring_available(pm->ring))
			break;
		nap_ms(2);
		check_peer(pm);
	}
	return px_stop(io);
}

static int px_poll_revents(snd_pcm_ioplug_t *io, struct pollfd *pfds,
			   unsigned int nfds, unsigned short *revents)
{
	mixer *pm = io->private_data;

	(void)pfds;
	(void)nfds;
	check_peer(pm);
	*revents = 0;
	if (pm->gone) {
		*revents = POLLERR;
	} else if (pm->capture) {
		/* a period of what the microphone gave is waiting */
		if (pm->ring && mg_ring_available(pm->ring) >= io->period_size)
			*revents = POLLIN;
	} else if (!pm->ring) {
		*revents = POLLOUT;
	} else {
		/* committed, not yet played */
		uint64_t queued =
		    __atomic_load_n(&io->appl_ptr, __ATOMIC_ACQUIRE) -
		    atomic_load(&pm->ring->consumed);

		if (io->buffer_size > queued &&
		    io->buffer_size - queued >= io->period_size)
			*revents = POLLOUT;
	}
	return 0;
}

static int px_hw_free(snd_pcm_ioplug_t *io)
{
	disconnect(io->private_data);
	return 0;
}

static int px_close(snd_pcm_ioplug_t *io)
{
	mixer *pm = io->private_data;

	disconnect(pm);
	close(pm->io.poll_fd);
	free(pm);
	return 0;
}

static const snd_pcm_ioplug_callback_t callbacks = {
    .start = px_start,
    .stop = px_stop,
    .pointer = px_pointer,
    .close = px_close,
    .hw_free = px_hw_free,
    .prepare = px_prepare,
    .drain = px_drain,
    .poll_revents = px_poll_revents,
};

static const snd_pcm_ioplug_callback_t capture_callbacks = {
    .start = px_start,
    .stop = px_stop,
    .pointer = px_capture_pointer,
    .transfer = px_transfer,
    .close = px_close,
    .hw_free = px_hw_free,
    .prepare = px_prepare,
    .poll_revents = px_poll_revents,
};

/* 48 kHz, S16_LE, stereo: plug converts everything else. */
static int constrain(snd_pcm_ioplug_t *io)
{
	static const unsigned int access[] = {SND_PCM_ACCESS_MMAP_INTERLEAVED,
					      SND_PCM_ACCESS_RW_INTERLEAVED};
	static const unsigned int format[] = {SND_PCM_FORMAT_S16_LE};
	int rc = snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_ACCESS, 2,
					       access);

	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_FORMAT,
						   1, format);
	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_minmax(
		    io, SND_PCM_IOPLUG_HW_CHANNELS, 2, 2);
	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_RATE,
						     48000, 48000);
	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_minmax(
		    io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 128 * 4, 8192 * 4);
	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_minmax(
		    io, SND_PCM_IOPLUG_HW_BUFFER_BYTES, 1024 * 4, 32768 * 4);
	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_minmax(
		    io, SND_PCM_IOPLUG_HW_PERIODS, 2, 64);
	return rc;
}

/* Reads the configuration node: only "server" is accepted. */
static int parse_config(snd_config_t *conf, const char **server)
{
	snd_config_iterator_t i;
	snd_config_iterator_t next;

	snd_config_for_each(i, next, conf)
	{
		snd_config_t *node = snd_config_iterator_entry(i);
		const char *id;

		if (snd_config_get_id(node, &id) < 0)
			continue;
		if (!strcmp(id, "comment") || !strcmp(id, "type") ||
		    !strcmp(id, "hint"))
			continue;
		if (!strcmp(id, "server")) {
			if (snd_config_get_string(node, server) < 0) {
				SNDERR("Invalid type for %s", id);
				return -EINVAL;
			}
			continue;
		}
		SNDERR("Unknown field %s", id);
		return -EINVAL;
	}
	return 0;
}

/* The ALSA macros fix the signature, whose root parameter is unused, and
 * end the plugin symbol with a semicolon of their own. */
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wextra-semi"
#endif
SND_PCM_PLUGIN_DEFINE_FUNC(mixer)
{
	const char *server = NULL;
	mixer *pm;
	int rc;

	rc = parse_config(conf, &server);
	if (rc < 0)
		return rc;
	pm = calloc(1, sizeof(*pm));
	if (!pm)
		return -ENOMEM;
	pm->capture = stream == SND_PCM_STREAM_CAPTURE;
	if (server)
		snprintf(pm->path, sizeof(pm->path), "%s", server);
	else if (!mg_proto_path(pm->path, sizeof(pm->path))) {
		free(pm);
		return -ENAMETOOLONG;
	}
	pm->io.poll_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	if (pm->io.poll_fd < 0) {
		rc = -errno;
		free(pm);
		return rc;
	}
	pm->io.version = SND_PCM_IOPLUG_VERSION;
	pm->io.name = "mixer";
	pm->io.poll_events = POLLIN;
	/* pseudo mmap, see pump(); a recording is read through transfer */
	pm->io.mmap_rw = pm->capture ? 0 : 1;
	pm->io.callback = pm->capture ? &capture_callbacks : &callbacks;
	pm->io.private_data = pm;
	rc = snd_pcm_ioplug_create(&pm->io, name, stream, mode);
	if (rc < 0) {
		close(pm->io.poll_fd);
		free(pm);
		return rc;
	}
	rc = constrain(&pm->io);
	if (rc < 0) {
		/* the close callback frees pm */
		snd_pcm_ioplug_delete(&pm->io);
		return rc;
	}
	*pcmp = pm->io.pcm;
	return 0;
}

SND_PCM_PLUGIN_SYMBOL(mixer)
#ifdef __clang__
#pragma clang diagnostic pop
#endif
