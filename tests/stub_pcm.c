/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * ALSA PCM plugin "stub", for the tests: a sound card that plays at the real
 * rate into a file, or records a constant, and that misbehaves when told to.
 *
 *   pcm.x { type stub dir "/some/dir" name "card" value 1000 }
 *
 * Files of dir named after the PCM command it, as long as they exist:
 *
 *   NAME.slow    opening it waits
 *   NAME.refuse  opening it fails
 *   NAME.hold    it takes no more audio, as a device that stopped
 *   NAME.stuck   writing to it does not return
 *   NAME.gone    writing to it fails
 *
 * and it writes there NAME.raw, the frames it played, NAME.open while it is
 * open, and NAME.twice when it was opened while it already was.
 */

#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define FRAME_BYTES 4u
#define TICK_NS 2000000L

typedef struct {
	snd_pcm_ioplug_t io;
	char base[256]; /* DIR/NAME */
	bool capture;
	int16_t value;
	int raw;
	uint64_t taken; /* frames written, or read, by the application */
	uint64_t done;	/* frames played, or recorded, by the card */
	double since;	/* the clock of done; 0 when it does not run */
} stub;

static double seconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void nap_ms(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};

	nanosleep(&t, NULL);
}

static void file_name(const stub *s, const char *suffix, char *path,
		      size_t size)
{
	snprintf(path, size, "%s.%s", s->base, suffix);
}

static bool told(const stub *s, const char *suffix)
{
	char path[300];

	file_name(s, suffix, path, sizeof(path));
	return access(path, F_OK) == 0;
}

static int create(const stub *s, const char *suffix, int flags)
{
	char path[300];

	file_name(s, suffix, path, sizeof(path));
	return open(path, O_WRONLY | O_CREAT | O_CLOEXEC | flags, 0600);
}

/* Lets the card run up to now. It waits, and does not fail, without audio. */
static void advance(stub *s)
{
	double now = seconds();
	uint64_t frames;

	if (s->since <= 0)
		return;
	frames = (uint64_t)((now - s->since) * s->io.rate);
	s->since += (double)frames / s->io.rate;
	if (told(s, "hold"))
		return;
	s->done += frames;
	if (!s->capture && s->done > s->taken)
		s->done = s->taken;
	if (s->capture && s->done > s->taken + s->io.buffer_size)
		s->done = s->taken + s->io.buffer_size;
}

static int stub_start(snd_pcm_ioplug_t *io)
{
	stub *s = io->private_data;

	s->since = seconds();
	return 0;
}

static int stub_stop(snd_pcm_ioplug_t *io)
{
	stub *s = io->private_data;

	s->since = 0;
	return 0;
}

static int stub_prepare(snd_pcm_ioplug_t *io)
{
	stub *s = io->private_data;

	s->taken = 0;
	s->done = 0;
	s->since = 0;
	return 0;
}

static snd_pcm_sframes_t stub_pointer(snd_pcm_ioplug_t *io)
{
	stub *s = io->private_data;

	advance(s);
	return (snd_pcm_sframes_t)(s->done % io->buffer_size);
}

static snd_pcm_sframes_t stub_transfer(snd_pcm_ioplug_t *io,
				       const snd_pcm_channel_area_t *areas,
				       snd_pcm_uframes_t offset,
				       snd_pcm_uframes_t size)
{
	stub *s = io->private_data;
	char *data = (char *)areas->addr +
		     (areas->first + (size_t)areas->step * offset) / 8u;

	while (told(s, "stuck"))
		nap_ms(5);
	if (told(s, "gone"))
		return -ENODEV;
	if (s->capture) {
		int16_t *samples = (int16_t *)data;

		for (size_t i = 0; i < 2 * (size_t)size; i++)
			samples[i] = s->value;
	} else if (write(s->raw, data, size * FRAME_BYTES) !=
		   (ssize_t)(size * FRAME_BYTES)) {
		return -EIO;
	}
	s->taken += size;
	return (snd_pcm_sframes_t)size;
}

static int stub_poll_revents(snd_pcm_ioplug_t *io, struct pollfd *pfds,
			     unsigned int nfds, unsigned short *revents)
{
	stub *s = io->private_data;
	uint64_t ticks;
	uint64_t ready;

	(void)pfds;
	(void)nfds;
	if (read(io->poll_fd, &ticks, sizeof(ticks)) < 0 && errno != EAGAIN)
		return -errno;
	advance(s);
	ready = s->capture ? s->done - s->taken
			   : io->buffer_size - (s->taken - s->done);
	*revents = 0;
	if (ready >= io->period_size)
		*revents = s->capture ? POLLIN : POLLOUT;
	return 0;
}

static int stub_close(snd_pcm_ioplug_t *io)
{
	stub *s = io->private_data;
	char path[300];

	file_name(s, "open", path, sizeof(path));
	unlink(path);
	if (s->raw >= 0)
		close(s->raw);
	close(io->poll_fd);
	free(s);
	return 0;
}

static const snd_pcm_ioplug_callback_t callbacks = {
    .start = stub_start,
    .stop = stub_stop,
    .prepare = stub_prepare,
    .pointer = stub_pointer,
    .transfer = stub_transfer,
    .poll_revents = stub_poll_revents,
    .close = stub_close,
};

static int constrain(snd_pcm_ioplug_t *io)
{
	static const unsigned int access[] = {SND_PCM_ACCESS_RW_INTERLEAVED};
	static const unsigned int format[] = {SND_PCM_FORMAT_S16_LE};
	int rc = snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_ACCESS, 1,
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
		    io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 256, 65536);
	if (rc >= 0)
		rc = snd_pcm_ioplug_set_param_minmax(
		    io, SND_PCM_IOPLUG_HW_PERIODS, 2, 64);
	return rc;
}

/* Waits, refuses or marks the PCM as open, as its files tell. */
static int open_card(stub *s)
{
	int mark;

	while (told(s, "slow"))
		nap_ms(5);
	if (told(s, "refuse"))
		return -ENODEV;
	mark = create(s, "open", O_EXCL);
	if (mark < 0) {
		mark = create(s, "twice", 0);
		if (mark >= 0)
			close(mark);
		return -EBUSY;
	}
	close(mark);
	return 0;
}

static int ticking_descriptor(void)
{
	struct itimerspec tick = {{0, TICK_NS}, {0, TICK_NS}};
	int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

	if (fd >= 0)
		timerfd_settime(fd, 0, &tick, NULL);
	return fd;
}

static int parse(snd_config_t *conf, const char **dir, const char **name,
		 long *value)
{
	snd_config_iterator_t i;
	snd_config_iterator_t next;

	snd_config_for_each(i, next, conf)
	{
		snd_config_t *node = snd_config_iterator_entry(i);
		const char *id;
		int rc = 0;

		if (snd_config_get_id(node, &id) < 0)
			continue;
		if (!strcmp(id, "dir"))
			rc = snd_config_get_string(node, dir);
		else if (!strcmp(id, "name"))
			rc = snd_config_get_string(node, name);
		else if (!strcmp(id, "value"))
			rc = snd_config_get_integer(node, value);
		if (rc < 0)
			return rc;
	}
	return *dir && *name ? 0 : -EINVAL;
}

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wextra-semi"
#endif
SND_PCM_PLUGIN_DEFINE_FUNC(stub)
{
	const char *dir = NULL;
	const char *label = NULL;
	long value = 0;
	stub *s;
	int rc = parse(conf, &dir, &label, &value);

	if (rc < 0)
		return rc;
	s = calloc(1, sizeof(*s));
	if (!s)
		return -ENOMEM;
	snprintf(s->base, sizeof(s->base), "%s/%s", dir, label);
	s->capture = stream == SND_PCM_STREAM_CAPTURE;
	s->value = (int16_t)value;
	rc = open_card(s);
	if (rc < 0) {
		free(s);
		return rc;
	}
	s->raw = s->capture ? -1 : create(s, "raw", O_APPEND);
	s->io.version = SND_PCM_IOPLUG_VERSION;
	s->io.name = "stub";
	s->io.callback = &callbacks;
	s->io.private_data = s;
	s->io.poll_fd = ticking_descriptor();
	s->io.poll_events = POLLIN;
	rc = snd_pcm_ioplug_create(&s->io, name, stream, mode);
	if (rc < 0) {
		stub_close(&s->io);
		return rc;
	}
	rc = constrain(&s->io);
	if (rc < 0) {
		snd_pcm_ioplug_delete(&s->io); /* closes it */
		return rc;
	}
	*pcmp = s->io.pcm;
	return 0;
}

SND_PCM_PLUGIN_SYMBOL(stub)
#ifdef __clang__
#pragma clang diagnostic pop
#endif
