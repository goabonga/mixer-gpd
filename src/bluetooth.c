/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/bluetooth.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define LINE_MAX_BYTES 512
#define FIELDS_MAX 5
#define READS_PER_POLL 16

struct mg_bt {
	int fd;
	char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	bool has_path;
	uint64_t retry_at;
	char line[LINE_MAX_BYTES];
	size_t used;
	bool skipping; /* the line being read is too long: dropped */
	mg_bt_device pending[MG_BT_DEVICES_MAX]; /* snapshot being received */
	size_t pending_count;
	mg_bt_device devices[MG_BT_DEVICES_MAX]; /* last complete snapshot */
	size_t count;
	unsigned int arrivals;
	bool synced; /* a complete snapshot arrived on this connection */
};

uint64_t mg_bt_now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000U + (uint64_t)t.tv_nsec / 1000000U;
}

const char *mg_bt_default_path(char *buffer, size_t size)
{
	const char *override = getenv("MIXER_BLUETOOTH_SOCKET");
	const char *dir = getenv("BLUETOOTH_RUNTIME_DIR");
	int n;

	if (override && *override)
		n = snprintf(buffer, size, "%s", override);
	else
		n = snprintf(buffer, size, "%s/bluetooth.sock",
			     dir && dir[0] == '/' ? dir : "/run/bluetooth");
	if (n < 0 || (size_t)n >= size ||
	    (size_t)n >= sizeof(((struct sockaddr_un *)0)->sun_path))
		return NULL;
	return buffer;
}

mg_bt *mg_bt_create(const char *path)
{
	mg_bt *bt = calloc(1, sizeof(*bt));
	char fallback[sizeof(bt->path)];

	if (!bt)
		return NULL;
	bt->fd = -1;
	if (!path)
		path = mg_bt_default_path(fallback, sizeof(fallback));
	if (path && strlen(path) < sizeof(bt->path)) {
		memcpy(bt->path, path, strlen(path) + 1);
		bt->has_path = true;
	}
	return bt;
}

void mg_bt_destroy(mg_bt *bt)
{
	if (!bt)
		return;
	if (bt->fd >= 0)
		close(bt->fd);
	free(bt);
}

bool mg_bt_connected(const mg_bt *bt)
{
	return bt->fd >= 0;
}

bool mg_bt_synced(const mg_bt *bt)
{
	return bt->synced;
}

int mg_bt_descriptor(const mg_bt *bt)
{
	return bt->fd;
}

size_t mg_bt_count(const mg_bt *bt)
{
	return bt->count;
}

const mg_bt_device *mg_bt_device_at(const mg_bt *bt, size_t index)
{
	return index < bt->count ? &bt->devices[index] : NULL;
}

static bool valid_address(const char *text)
{
	if (strlen(text) != MG_BT_ADDR_LENGTH)
		return false;
	for (size_t i = 0; i < MG_BT_ADDR_LENGTH; i++)
		if (!isxdigit((unsigned char)text[i]))
			return false;
	return true;
}

const mg_bt_device *mg_bt_find(const mg_bt *bt, const char *addr)
{
	for (size_t i = 0; i < bt->count; i++)
		if (!strcasecmp(bt->devices[i].addr, addr))
			return &bt->devices[i];
	return NULL;
}

const mg_bt_device *mg_bt_latest(const mg_bt *bt)
{
	const mg_bt_device *latest = NULL;

	for (size_t i = 0; i < bt->count; i++)
		if (bt->devices[i].arrival > (latest ? latest->arrival : 0))
			latest = &bt->devices[i];
	return latest;
}

bool mg_bt_address_text(const char *addr, char *out, size_t size)
{
	if (size < MG_BT_ADDR_TEXT || !valid_address(addr))
		return false;
	for (size_t byte = 0; byte < 6; byte++) {
		const char *pair = addr + 2 * (5 - byte);

		out[3 * byte] = (char)toupper((unsigned char)pair[0]);
		out[3 * byte + 1] = (char)toupper((unsigned char)pair[1]);
		out[3 * byte + 2] = byte < 5 ? ':' : '\0';
	}
	return true;
}

/* Splits line at its tabs, in place; the last field keeps the rest. */
static size_t split(char *line, char *fields[], size_t max)
{
	size_t n = 0;

	fields[n++] = line;
	for (char *p = line; *p && n < max; p++) {
		if (*p == '\t') {
			*p = '\0';
			fields[n++] = p + 1;
		}
	}
	return n;
}

static bool parse_state(const char *text, mg_bt_state *state)
{
	static const char *const names[] = {"connecting", "ready", "streaming"};

	for (int i = 0; i < 3; i++) {
		if (!strcmp(text, names[i])) {
			*state = (mg_bt_state)i;
			return true;
		}
	}
	return false;
}

static bool parse_volume(const char *text, int *volume)
{
	char *end;
	long v = strtol(text, &end, 10);

	if (end == text || *end || v < -1 || v > 100)
		return false;
	*volume = (int)v;
	return true;
}

static void add_audio(mg_bt *bt, char *fields[])
{
	mg_bt_device device = {0};

	if (bt->pending_count >= MG_BT_DEVICES_MAX ||
	    !valid_address(fields[1]) ||
	    !parse_state(fields[2], &device.state) ||
	    !parse_volume(fields[3], &device.volume))
		return;
	memcpy(device.addr, fields[1], MG_BT_ADDR_LENGTH + 1);
	snprintf(device.name, sizeof(device.name), "%s", fields[4]);
	bt->pending[bt->pending_count++] = device;
}

/* Numbers the devices of a complete snapshot, from what they were before. */
static void number_arrivals(mg_bt *bt)
{
	bt->arrivals++;
	for (size_t i = 0; i < bt->pending_count; i++) {
		mg_bt_device *device = &bt->pending[i];
		const mg_bt_device *before = mg_bt_find(bt, device->addr);

		if (device->state == MG_BT_CONNECTING)
			device->arrival = 0;
		else if (before && before->arrival)
			device->arrival = before->arrival;
		else
			device->arrival = bt->arrivals;
	}
}

static void handle_line(mg_bt *bt, char *line)
{
	char *fields[FIELDS_MAX];
	size_t n = split(line, fields, FIELDS_MAX);

	if (!strcmp(fields[0], "state")) {
		bt->pending_count = 0; /* first line of a snapshot */
	} else if (!strcmp(fields[0], "audio") && n == FIELDS_MAX) {
		add_audio(bt, fields);
	} else if (!strcmp(fields[0], "end") && n == 1) {
		number_arrivals(bt);
		memcpy(bt->devices, bt->pending,
		       bt->pending_count * sizeof(*bt->devices));
		bt->count = bt->pending_count;
		bt->pending_count = 0;
		bt->synced = true;
	}
}

static void feed(mg_bt *bt, const char *data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		if (data[i] == '\n') {
			if (!bt->skipping) {
				bt->line[bt->used] = '\0';
				handle_line(bt, bt->line);
			}
			bt->used = 0;
			bt->skipping = false;
		} else if (bt->used + 1 < sizeof(bt->line)) {
			bt->line[bt->used++] = data[i];
		} else {
			bt->skipping = true;
		}
	}
}

static void drop(mg_bt *bt, uint64_t now)
{
	if (bt->fd >= 0)
		close(bt->fd);
	bt->fd = -1;
	bt->used = 0;
	bt->skipping = false;
	bt->pending_count = 0;
	bt->count = 0;
	bt->synced = false;
	bt->retry_at = now + MG_BT_RETRY_MS;
}

static void try_connect(mg_bt *bt, uint64_t now)
{
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

	bt->retry_at = now + MG_BT_RETRY_MS;
	if (fd < 0)
		return;
	memcpy(address.sun_path, bt->path, strlen(bt->path) + 1);
	if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
		close(fd);
		return;
	}
	bt->fd = fd;
}

bool mg_bt_poll(mg_bt *bt, uint64_t now)
{
	char buffer[4096];

	if (bt->fd < 0) {
		if (!bt->has_path || now < bt->retry_at)
			return false;
		try_connect(bt, now);
		if (bt->fd < 0)
			return false;
	}
	for (int i = 0; i < READS_PER_POLL; i++) {
		ssize_t n = recv(bt->fd, buffer, sizeof(buffer), MSG_DONTWAIT);

		if (n > 0) {
			feed(bt, buffer, (size_t)n);
		} else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
			drop(bt, now);
			return false;
		} else if (errno == EAGAIN) {
			break;
		}
	}
	return true;
}

static int send_line(mg_bt *bt, const char *line, size_t size)
{
	ssize_t n;

	if (bt->fd < 0)
		return -ENOTCONN;
	n = send(bt->fd, line, size, MSG_NOSIGNAL | MSG_DONTWAIT);
	if (n == (ssize_t)size)
		return 0;
	if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return -EAGAIN;
	/* A line cut in the middle would corrupt the next one. */
	drop(bt, mg_bt_now());
	return n < 0 ? -errno : -EIO;
}

static int command(mg_bt *bt, const char *verb, const char *addr, int value)
{
	char line[64];
	int n;

	if (!valid_address(addr))
		return -EINVAL;
	n = value < 0
		? snprintf(line, sizeof(line), "%s %s\n", verb, addr)
		: snprintf(line, sizeof(line), "%s %s %d\n", verb, addr, value);
	return send_line(bt, line, (size_t)n);
}

int mg_bt_volume(mg_bt *bt, const char *addr, int percent)
{
	if (percent < 0 || percent > 100)
		return -EINVAL;
	return command(bt, "volume", addr, percent);
}

int mg_bt_connect_device(mg_bt *bt, const char *addr)
{
	return command(bt, "connect", addr, -1);
}

int mg_bt_disconnect_device(mg_bt *bt, const char *addr)
{
	return command(bt, "disconnect", addr, -1);
}

void mg_bt_note_volume(mg_bt *bt, const char *addr, int percent)
{
	for (size_t i = 0; i < bt->count; i++)
		if (!strcasecmp(bt->devices[i].addr, addr))
			bt->devices[i].volume = percent;
}
