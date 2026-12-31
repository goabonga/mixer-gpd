/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/bluetooth.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define A1 "01020304050601"
#define A2 "aabbccddeeff01"

/* A fake bluetooth-daemon: one client at a time, the commands it received. */
typedef struct {
	int listener;
	int client;
	char path[108];
	char received[1024];
	size_t used;
} fake;

static char directory[] = "/tmp/mg_bt_XXXXXX";

static void nap(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};

	nanosleep(&t, NULL);
}

static void fake_start(fake *f)
{
	struct sockaddr_un address = {.sun_family = AF_UNIX};

	f->client = -1;
	f->used = 0;
	f->received[0] = '\0';
	unlink(f->path);
	memcpy(address.sun_path, f->path, strlen(f->path) + 1);
	f->listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if (f->listener < 0) {
		perror("socket");
		exit(1);
	}
	CHECK(bind(f->listener, (struct sockaddr *)&address, sizeof(address)) ==
	      0);
	CHECK(listen(f->listener, 4) == 0);
}

static void fake_stop(fake *f)
{
	if (f->client >= 0)
		close(f->client);
	if (f->listener >= 0)
		close(f->listener);
	f->client = f->listener = -1;
	unlink(f->path);
}

/* Accepts the client waiting, if any. */
static bool fake_accept(fake *f)
{
	int fd = accept4(f->listener, NULL, NULL, SOCK_NONBLOCK);

	if (fd < 0)
		return false;
	if (f->client >= 0)
		close(f->client);
	f->client = fd;
	return true;
}

static void fake_send(fake *f, const char *text)
{
	CHECK(write(f->client, text, strlen(text)) == (ssize_t)strlen(text));
}

/* Collects what the client sent. */
static const char *fake_commands(fake *f)
{
	ssize_t n = read(f->client, f->received + f->used,
			 sizeof(f->received) - f->used - 1);

	if (n > 0)
		f->used += (size_t)n;
	f->received[f->used] = '\0';
	return f->received;
}

/* The client polls a few times so that what was sent has arrived. */
static void settle(mg_bt *bt, uint64_t *now)
{
	for (int i = 0; i < 5; i++) {
		mg_bt_poll(bt, *now);
		nap(2);
	}
}

static fake server;

static const char snapshot_two[] = "state\t0\t1\t0\t0\t0\t0\t0\n"
				   "adapter\t00:11:22:33:44:55\tlaptop\n"
				   "status\tready\n"
				   "warning\t\n"
				   "prompt\t\n"
				   "device\t" A1 "\t5\t0\tHeadset\n"
				   "device\tdeadbeef000001\t1\t-60\tKeyboard\n"
				   "audio\t" A1 "\tstreaming\t40\tHeadset\n"
				   "audio\t" A2 "\tready\t-1\tKitchen speaker\n"
				   "future\tsomething\tnew\n"
				   "end\n";

static void restore(const char *name, char *copy)
{
	if (copy)
		setenv(name, copy, 1);
	else
		unsetenv(name);
	free(copy);
}

static void test_default_path(void)
{
	char buffer[128];
	char *saved = getenv("BLUETOOTH_RUNTIME_DIR");
	char *copy = saved ? strdup(saved) : NULL;
	char *saved_socket = getenv("MIXER_BLUETOOTH_SOCKET");
	char *copy_socket = saved_socket ? strdup(saved_socket) : NULL;

	unsetenv("MIXER_BLUETOOTH_SOCKET");
	unsetenv("BLUETOOTH_RUNTIME_DIR");
	CHECK(mg_bt_default_path(buffer, sizeof(buffer)) == buffer);
	CHECK(strcmp(buffer, "/run/bluetooth/bluetooth.sock") == 0);
	CHECK(mg_bt_default_path(buffer, 8) == NULL);
	setenv("BLUETOOTH_RUNTIME_DIR", "/tmp/bt", 1);
	CHECK(mg_bt_default_path(buffer, sizeof(buffer)) == buffer);
	CHECK(strcmp(buffer, "/tmp/bt/bluetooth.sock") == 0);
	setenv("BLUETOOTH_RUNTIME_DIR", "relative", 1); /* ignored */
	CHECK(mg_bt_default_path(buffer, sizeof(buffer)) == buffer);
	CHECK(strcmp(buffer, "/run/bluetooth/bluetooth.sock") == 0);

	/* MIXER_BLUETOOTH_SOCKET wins. */
	setenv("MIXER_BLUETOOTH_SOCKET", "/tmp/other.sock", 1);
	setenv("BLUETOOTH_RUNTIME_DIR", "/tmp/bt", 1);
	CHECK(mg_bt_default_path(buffer, sizeof(buffer)) == buffer);
	CHECK(strcmp(buffer, "/tmp/other.sock") == 0);
	CHECK(mg_bt_default_path(buffer, 8) == NULL);
	setenv("MIXER_BLUETOOTH_SOCKET", "", 1); /* empty: ignored */
	CHECK(mg_bt_default_path(buffer, sizeof(buffer)) == buffer);
	CHECK(strcmp(buffer, "/tmp/bt/bluetooth.sock") == 0);

	restore("MIXER_BLUETOOTH_SOCKET", copy_socket);
	restore("BLUETOOTH_RUNTIME_DIR", copy);
}

static void test_address_text(void)
{
	char text[MG_BT_ADDR_TEXT];

	/* the bytes come least significant first, then the address type */
	CHECK(mg_bt_address_text("11223344556600", text, sizeof(text)));
	CHECK(strcmp(text, "66:55:44:33:22:11") == 0);
	CHECK(mg_bt_address_text("0a0B0c0D0e0F01", text, sizeof(text)));
	CHECK(strcmp(text, "0F:0E:0D:0C:0B:0A") == 0);
	CHECK(!mg_bt_address_text("1122334455660", text, sizeof(text)));
	CHECK(!mg_bt_address_text("112233445566000", text, sizeof(text)));
	CHECK(!mg_bt_address_text("1122334455660Z", text, sizeof(text)));
	CHECK(!mg_bt_address_text("11223344556600", text, MG_BT_ADDR_TEXT - 1));
}

static void test_absent(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	uint64_t now = 100;

	CHECK(bt != NULL);
	CHECK(!mg_bt_connected(bt));
	CHECK(mg_bt_descriptor(bt) == -1);
	CHECK(!mg_bt_poll(bt, now));
	CHECK(mg_bt_count(bt) == 0);
	CHECK(mg_bt_device_at(bt, 0) == NULL);
	CHECK(mg_bt_volume(bt, A1, 50) == -ENOTCONN);
	CHECK(mg_bt_connect_device(bt, A1) == -ENOTCONN);
	CHECK(mg_bt_disconnect_device(bt, A1) == -ENOTCONN);
	mg_bt_destroy(bt);
	mg_bt_destroy(NULL);
}

static void test_snapshot(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	const mg_bt_device *d;
	uint64_t now = 0;

	fake_start(&server);
	CHECK(mg_bt_poll(bt, now));
	CHECK(fake_accept(&server));
	CHECK(mg_bt_connected(bt));
	CHECK(mg_bt_descriptor(bt) >= 0);

	fake_send(&server, snapshot_two);
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 2);
	d = mg_bt_device_at(bt, 0);
	CHECK(d && strcmp(d->addr, A1) == 0 && strcmp(d->name, "Headset") == 0);
	CHECK(d && d->state == MG_BT_STREAMING && d->volume == 40);
	d = mg_bt_device_at(bt, 1);
	CHECK(d && strcmp(d->addr, A2) == 0 &&
	      strcmp(d->name, "Kitchen speaker") == 0);
	CHECK(d && d->state == MG_BT_READY && d->volume == -1);
	CHECK(mg_bt_device_at(bt, 2) == NULL);
	CHECK(mg_bt_find(bt, "AABBCCDDEEFF01") == mg_bt_device_at(bt, 1));
	CHECK(mg_bt_find(bt, "00000000000000") == NULL);

	/* A snapshot replaces the previous one. */
	fake_send(&server, "state\t0\t1\t0\t0\t0\t0\t0\n"
			   "audio\t" A2 "\tconnecting\t10\tKitchen speaker\n"
			   "end\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);
	d = mg_bt_device_at(bt, 0);
	CHECK(d && strcmp(d->addr, A2) == 0 && d->state == MG_BT_CONNECTING &&
	      d->volume == 10);

	fake_send(&server, "state\t0\t1\t0\t0\t0\t0\t0\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 0);

	mg_bt_destroy(bt);
	fake_stop(&server);
}

static void test_tolerance(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	char big[2000];
	uint64_t now = 0;

	fake_start(&server);
	mg_bt_poll(bt, now);
	CHECK(fake_accept(&server));

	memset(big, 'x', sizeof(big) - 2);
	big[sizeof(big) - 2] = '\n';
	big[sizeof(big) - 1] = '\0';
	fake_send(&server, "state\t0\n"
			   "audio\t" A1 "\tbroken\t40\tBad state\n"
			   "audio\tnothex\tready\t40\tBad address\n"
			   "audio\t" A1 "\tready\t101\tBad volume\n"
			   "audio\t" A1 "\tready\tloud\tNot a number\n"
			   "audio\t" A1 "\tready\t40\n"
			   "audio\n"
			   "\n"
			   "\t\t\t\n"
			   "end\textra\n");
	fake_send(&server, big);
	fake_send(&server, "audio\t" A2 "\tready\t30\tGood\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);
	CHECK(mg_bt_device_at(bt, 0) &&
	      strcmp(mg_bt_device_at(bt, 0)->name, "Good") == 0);

	/* A name longer than the field is cut, never overflowed. */
	fake_send(&server, "state\t0\n");
	fake_send(&server, "audio\t" A1 "\tready\t5\t");
	fake_send(&server, "0123456789012345678901234567890123456789"
			   "0123456789012345678901234567890123456789\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);
	CHECK(mg_bt_device_at(bt, 0) &&
	      strlen(mg_bt_device_at(bt, 0)->name) == MG_BT_NAME_MAX - 1);

	/* A snapshot arriving a few bytes at a time. */
	fake_send(&server, "sta");
	settle(bt, &now);
	fake_send(&server, "te\t0\naudio\t" A2 "\tre");
	settle(bt, &now);
	fake_send(&server, "ady\t77\tSlow\n");
	settle(bt, &now);
	/* Nothing is taken before "end". */
	CHECK(mg_bt_device_at(bt, 0) && mg_bt_device_at(bt, 0)->volume == 5);
	fake_send(&server, "end\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);
	CHECK(mg_bt_device_at(bt, 0) &&
	      strcmp(mg_bt_device_at(bt, 0)->name, "Slow") == 0 &&
	      mg_bt_device_at(bt, 0)->volume == 77);

	mg_bt_destroy(bt);
	fake_stop(&server);
}

static void test_sync_and_local_volume(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	uint64_t now = 0;

	fake_start(&server);
	CHECK(!mg_bt_synced(bt));
	mg_bt_poll(bt, now);
	CHECK(fake_accept(&server));
	settle(bt, &now);
	CHECK(mg_bt_connected(bt) && !mg_bt_synced(bt));

	/* Not synced before "end", even with devices on the way. */
	fake_send(&server, "state\t0\naudio\t" A1 "\tready\t40\tHeadset\n");
	settle(bt, &now);
	CHECK(!mg_bt_synced(bt) && mg_bt_count(bt) == 0);
	fake_send(&server, "end\n");
	settle(bt, &now);
	CHECK(mg_bt_synced(bt) && mg_bt_count(bt) == 1);

	/* A volume just sent shows at once, and the next snapshot has the last
	 * word. */
	mg_bt_note_volume(bt, "01020304050601", 65);
	CHECK(mg_bt_device_at(bt, 0)->volume == 65);
	mg_bt_note_volume(bt, "AABBCCDDEEFF01",
			  1); /* unknown device: ignored */
	CHECK(mg_bt_device_at(bt, 0)->volume == 65);
	fake_send(&server,
		  "state\t0\naudio\t" A1 "\tready\t60\tHeadset\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_device_at(bt, 0)->volume == 60);

	/* Losing the daemon loses the synchronisation. */
	fake_stop(&server);
	now += 10;
	settle(bt, &now);
	CHECK(!mg_bt_connected(bt) && !mg_bt_synced(bt));
	mg_bt_destroy(bt);
}

static void test_limit(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	char text[1024] = "state\t0\n";
	size_t used = strlen(text);
	uint64_t now = 0;

	fake_start(&server);
	mg_bt_poll(bt, now);
	CHECK(fake_accept(&server));
	for (int i = 0; i < MG_BT_DEVICES_MAX + 3; i++) {
		char line[96];

		snprintf(line, sizeof(line),
			 "audio\t01020304050%d00\tready\t%d\tD%d\n", i % 10, i,
			 i);
		used += (size_t)snprintf(text + used, sizeof(text) - used, "%s",
					 line);
	}
	snprintf(text + used, sizeof(text) - used, "end\n");
	fake_send(&server, text);
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == MG_BT_DEVICES_MAX);
	CHECK(mg_bt_device_at(bt, MG_BT_DEVICES_MAX - 1) &&
	      mg_bt_device_at(bt, MG_BT_DEVICES_MAX - 1)->volume ==
		  MG_BT_DEVICES_MAX - 1);
	mg_bt_destroy(bt);
	fake_stop(&server);
}

static void test_truncated(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	uint64_t now = 0;

	fake_start(&server);
	mg_bt_poll(bt, now);
	CHECK(fake_accept(&server));
	fake_send(&server, "state\t0\naudio\t" A1 "\tready\t40\tKept\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);

	/* Cut before "end": the previous snapshot stays. */
	fake_send(&server, "state\t0\naudio\t" A2 "\tready\t50\tLost\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);
	CHECK(strcmp(mg_bt_device_at(bt, 0)->name, "Kept") == 0);

	/* The daemon goes away in the middle of it: nothing is left. */
	close(server.client);
	server.client = -1;
	now += 10;
	settle(bt, &now);
	CHECK(!mg_bt_connected(bt));
	CHECK(mg_bt_count(bt) == 0);
	mg_bt_destroy(bt);
	fake_stop(&server);
}

static void test_commands(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	uint64_t now = 0;

	fake_start(&server);
	mg_bt_poll(bt, now);
	CHECK(fake_accept(&server));
	CHECK(mg_bt_volume(bt, A1, 0) == 0);
	CHECK(mg_bt_volume(bt, A2, 100) == 0);
	CHECK(mg_bt_connect_device(bt, A1) == 0);
	CHECK(mg_bt_disconnect_device(bt, A2) == 0);
	nap(5);
	CHECK(strcmp(fake_commands(&server), "volume " A1 " 0\n"
					     "volume " A2 " 100\n"
					     "connect " A1 "\n"
					     "disconnect " A2 "\n") == 0);

	/* Invalid requests send nothing. */
	CHECK(mg_bt_volume(bt, A1, -1) == -EINVAL);
	CHECK(mg_bt_volume(bt, A1, 101) == -EINVAL);
	CHECK(mg_bt_volume(bt, "short", 50) == -EINVAL);
	CHECK(mg_bt_volume(bt, "zz020304050601", 50) == -EINVAL);
	CHECK(mg_bt_volume(bt, A1 "00", 50) == -EINVAL);
	CHECK(mg_bt_connect_device(bt, "") == -EINVAL);
	CHECK(mg_bt_disconnect_device(bt, "01020304050601\n") == -EINVAL);
	nap(5);
	{
		size_t before = server.used;

		fake_commands(&server);
		CHECK(server.used == before);
	}
	mg_bt_destroy(bt);
	fake_stop(&server);
}

/* The device that got ready last, whatever the order they are listed in. */
static void test_latest(void)
{
	uint64_t now = 1000;
	mg_bt *bt;

	fake_start(&server);
	bt = mg_bt_create(server.path);
	CHECK(mg_bt_latest(bt) == NULL);
	CHECK(mg_bt_poll(bt, now));
	CHECK(fake_accept(&server));
	fake_send(&server, "state\t0\naudio\t" A1 "\tready\t40\tOne\naudio\t" A2
			   "\tconnecting\t-1\tTwo\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_latest(bt) == mg_bt_find(bt, A1));
	fake_send(&server, "state\t0\naudio\t" A1 "\tstreaming\t40\tOne\naudio"
			   "\t" A2 "\tready\t50\tTwo\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_latest(bt) == mg_bt_find(bt, A2));
	/* it went and came back */
	fake_send(&server, "state\t0\naudio\t" A2 "\tready\t50\tTwo\nend\n");
	settle(bt, &now);
	fake_send(&server, "state\t0\naudio\t" A1 "\tready\t40\tOne\naudio\t" A2
			   "\tready\t50\tTwo\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_latest(bt) == mg_bt_find(bt, A1));
	mg_bt_destroy(bt);
	fake_stop(&server);
}

static void test_reconnect(void)
{
	mg_bt *bt = mg_bt_create(server.path);
	uint64_t now = 1000;

	/* Nothing listens: tried again every second, not at every call. */
	CHECK(!mg_bt_poll(bt, now));
	fake_start(&server);
	now += MG_BT_RETRY_MS - 1;
	CHECK(!mg_bt_poll(bt, now));
	CHECK(!fake_accept(&server));
	now += 1;
	CHECK(mg_bt_poll(bt, now));
	CHECK(fake_accept(&server));
	fake_send(&server,
		  "state\t0\naudio\t" A1 "\tready\t40\tHeadset\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);

	/* The daemon disappears: the devices go with it. */
	fake_stop(&server);
	now += 10;
	settle(bt, &now);
	CHECK(!mg_bt_connected(bt));
	CHECK(mg_bt_count(bt) == 0);
	CHECK(mg_bt_volume(bt, A1, 10) == -ENOTCONN);

	/* And it comes back. */
	fake_start(&server);
	now += MG_BT_RETRY_MS / 2;
	CHECK(!mg_bt_poll(bt, now));
	now += MG_BT_RETRY_MS;
	CHECK(mg_bt_poll(bt, now));
	CHECK(fake_accept(&server));
	fake_send(&server,
		  "state\t0\naudio\t" A2 "\tstreaming\t90\tBack\nend\n");
	settle(bt, &now);
	CHECK(mg_bt_count(bt) == 1);
	CHECK(strcmp(mg_bt_device_at(bt, 0)->name, "Back") == 0);
	CHECK(mg_bt_volume(bt, A2, 20) == 0);
	nap(5);
	CHECK(strcmp(fake_commands(&server), "volume " A2 " 20\n") == 0);
	mg_bt_destroy(bt);
	fake_stop(&server);
}

int main(void)
{
	if (!mkdtemp(directory)) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(server.path, sizeof(server.path), "%s/bluetooth.sock",
		 directory);
	server.listener = server.client = -1;

	test_default_path();
	test_address_text();
	test_absent();
	test_snapshot();
	test_sync_and_local_volume();
	test_tolerance();
	test_limit();
	test_truncated();
	test_commands();
	test_latest();
	test_reconnect();

	rmdir(directory);
	return check_finish(
	    "bluetooth client: snapshots, tolerance, commands, reconnection");
}
