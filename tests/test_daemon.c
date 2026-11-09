/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/ring.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FRAMES 4800u
#define CHUNK 2400u

static char binary[512];

static void nap(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};

	nanosleep(&t, NULL);
}

static void wait_for_socket(const char *path)
{
	struct stat st;

	for (int i = 0; i < 100 && stat(path, &st); i++)
		nap(20);
}

/* Starts the daemon on a socket and a PCM; stderr goes to /dev/null. */
static pid_t start(const char *path, const char *device)
{
	pid_t pid = fork();

	if (pid == 0) {
		if (!freopen("/dev/null", "w", stderr))
			_exit(126);
		/* NOLINTNEXTLINE(clang-analyzer-optin.taint.GenericTaint) */
		execl(binary, binary, "--socket", path, "--device", device,
		      (char *)NULL);
		_exit(127);
	}
	return pid;
}

static void stop(pid_t pid)
{
	int status = 0;

	CHECK(kill(pid, SIGTERM) == 0);
	CHECK(waitpid(pid, &status, 0) == pid);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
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

/* Connects a player; returns its ring or NULL. */
static mg_ring *play(const char *path, int *fd)
{
	mg_msg request = {.version = MG_PROTO_VERSION,
			  .type = MG_MSG_PLAY,
			  .u.play = {FRAMES}};
	mg_msg reply = {0};
	int memory = -1;
	void *mapping;

	*fd = mg_proto_connect(path);
	CHECK(*fd >= 0);
	CHECK(mg_proto_send(*fd, &request, -1) == 0);
	CHECK(mg_proto_recv(*fd, &reply, &memory) == 0);
	CHECK(reply.type == MG_MSG_ACCEPT && memory >= 0);
	if (memory < 0)
		return NULL;
	mapping = mmap(NULL, mg_ring_bytes(FRAMES), PROT_READ | PROT_WRITE,
		       MAP_SHARED, memory, 0);
	CHECK(mapping != MAP_FAILED);
	if (mapping == MAP_FAILED)
		return NULL;
	return mg_ring_attach(mapping, mg_ring_bytes(FRAMES));
}

/* Writes half a ring of audio, starts the stream and waits for it to drain. */
static void feed_and_drain(mg_ring *ring)
{
	static int16_t audio[2 * CHUNK];

	for (size_t i = 0; i < 2 * (size_t)CHUNK; i++)
		audio[i] = 8000;
	CHECK(mg_ring_write(ring, audio, CHUNK) == CHUNK);
	atomic_store(&ring->running, 1);
	for (int i = 0; i < 100 && mg_ring_available(ring); i++)
		nap(20);
	CHECK(mg_ring_available(ring) == 0);
}

static void test_output(const char *dir)
{
	char path[256];
	struct stat st;
	mg_msg state;
	mg_ring *ring;
	int player;
	int control;
	int closed = 0;
	pid_t daemon;

	snprintf(path, sizeof(path), "%s/daemon.sock", dir);
	daemon = start(path, "null");
	wait_for_socket(path);
	ring = play(path, &player);
	control = mg_proto_connect(path);
	CHECK(ring != NULL && control >= 0);
	if (!ring || control < 0)
		return;
	state = list(control);
	CHECK(state.u.state.count == 1 && !state.u.state.output_open);

	/* Starting a player makes the daemon open the output. */
	feed_and_drain(ring);
	state = list(control);
	CHECK(state.u.state.output_open == 1);
	CHECK(state.u.state.peak_db > -20 &&
	      state.u.state.clients[0].peak_db > -20);

	/* When the player stops, the output is released after a short idle. */
	atomic_store(&ring->running, 0);
	for (int i = 0; i < 100 && !closed; i++) {
		nap(50);
		closed = !list(control).u.state.output_open;
	}
	CHECK(closed);
	stop(daemon);
	/* the socket file is left for the next start to replace */
	CHECK(stat(path, &st) == 0);
}

/* With a sound card that cannot be opened, players are still drained. */
static void test_no_card(const char *dir)
{
	char path[256];
	mg_ring *ring;
	int player;
	pid_t daemon;

	snprintf(path, sizeof(path), "%s/broken.sock", dir);
	daemon = start(path, "no_such_pcm");
	wait_for_socket(path);
	ring = play(path, &player);
	CHECK(ring != NULL);
	if (ring)
		feed_and_drain(ring);
	stop(daemon);
}

/* Started by systemd, the daemon serves the socket it inherits as fd 3. */
static void test_inherited(const char *dir)
{
	char path[256];
	int passed;
	int player;
	int control;
	pid_t daemon;

	snprintf(path, sizeof(path), "%s/inherited.sock", dir);
	passed = mg_proto_listen(path);
	CHECK(passed >= 0);
	if (passed < 0)
		return;
	daemon = fork();
	if (daemon == 0) {
		char pid[16];

		if (passed != 3) {
			dup2(passed, 3);
			close(passed);
		}
		snprintf(pid, sizeof(pid), "%d", (int)getpid());
		setenv("LISTEN_PID", pid, 1);
		setenv("LISTEN_FDS", "1", 1);
		/* NOLINTNEXTLINE(clang-analyzer-optin.taint.GenericTaint) */
		execl(binary, binary, "--device", "null", (char *)NULL);
		_exit(127);
	}
	close(passed);
	/* the connection waits in the backlog until the daemon runs */
	player = mg_proto_connect(path);
	control = mg_proto_connect(path);
	CHECK(player >= 0 && control >= 0);
	CHECK(list(control).u.state.count == 0);
	stop(daemon);
}

/* ---- the output follows the Bluetooth devices ---- */

#define SNAPSHOT_NONE "state\t0\t1\t0\t0\t0\t0\t0\nend\n"
#define SNAPSHOT_READY                                                         \
	"state\t0\t1\t0\t0\t0\t0\t0\n"                                         \
	"audio\t01020304050601\tready\t40\tHeadset\nend\n"
#define SNAPSHOT_STREAMING                                                     \
	"state\t0\t1\t0\t0\t0\t0\t0\n"                                         \
	"audio\t01020304050601\tstreaming\t40\tHeadset\nend\n"
#define SNAPSHOT_CONNECTING                                                    \
	"state\t0\t1\t0\t0\t0\t0\t0\n"                                         \
	"audio\t01020304050601\tconnecting\t-1\tHeadset\nend\n"

/* A fake bluetooth-daemon: the daemon connects, and gets the snapshots sent. */
typedef struct {
	int listener;
	int client;
	char path[256];
} fake_bt;

static void bt_open(fake_bt *bt, const char *dir, const char *name)
{
	struct sockaddr_un address = {.sun_family = AF_UNIX};

	bt->client = -1;
	snprintf(bt->path, sizeof(bt->path), "%s/%s", dir, name);
	unlink(bt->path);
	memcpy(address.sun_path, bt->path, strlen(bt->path) + 1);
	bt->listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if (bt->listener < 0) {
		perror("socket");
		exit(2);
	}
	CHECK(bind(bt->listener, (struct sockaddr *)&address,
		   sizeof(address)) == 0);
	CHECK(listen(bt->listener, 4) == 0);
}

static void bt_close(fake_bt *bt)
{
	if (bt->client >= 0)
		close(bt->client);
	close(bt->listener);
	unlink(bt->path);
}

/* Sends a snapshot to the daemon, once it has connected. */
static void bt_send(fake_bt *bt, const char *snapshot)
{
	for (int i = 0; i < 200 && bt->client < 0; i++) {
		bt->client = accept4(bt->listener, NULL, NULL, SOCK_CLOEXEC);
		if (bt->client < 0)
			nap(20);
	}
	CHECK(bt->client >= 0);
	if (bt->client >= 0)
		CHECK(write(bt->client, snapshot, strlen(snapshot)) ==
		      (ssize_t)strlen(snapshot));
}

/* Starts the daemon on two PCMs that do nothing, its log in a file. */
static pid_t start_logged(const char *dir, const char *name, const char *socket,
			  const char *bluetooth_args)
{
	char conf[300];
	char path[300];
	char log[300];
	pid_t pid;
	FILE *f;

	snprintf(conf, sizeof(conf), "%s/alsa.conf", dir);
	f = fopen(conf, "w");
	CHECK(f != NULL);
	if (f) {
		/* bt_dev is how the daemon opens a device by its address */
		fputs("pcm.card_out { type null }\npcm.bt_out { type null }\n"
		      "pcm.silence { type null }\n"
		      "pcm.bt_dev { @args [ ADDRESS ] "
		      "@args.ADDRESS { type string } type null }\n",
		      f);
		/* the microphones: files with a constant each, read as a
		 * capture */
		fprintf(f,
			"pcm.card_in { type file file \"/dev/null\" infile "
			"\"%s/card.raw\" format raw slave.pcm \"silence\" }\n"
			"pcm.bt_mic { @args [ ADDRESS ] @args.ADDRESS { type "
			"string } type file file \"/dev/null\" infile "
			"\"%s/bt.raw\" format raw slave.pcm \"silence\" }\n",
			dir, dir);
		fclose(f);
	}
	snprintf(path, sizeof(path), "%s/%s.sock", dir, name);
	snprintf(log, sizeof(log), "%s/%s.log", dir, name);
	pid = fork();
	if (pid == 0) {
		if (!freopen(log, "w", stderr))
			_exit(126);
		setenv("ALSA_CONFIG_PATH", conf, 1);
		setenv("MIXER_BLUETOOTH_SOCKET", socket, 1);
		/* NOLINTNEXTLINE(clang-analyzer-optin.taint.GenericTaint) */
		execl(binary, binary, "--socket", path, "--device", "card_out",
		      "--bluetooth-device", bluetooth_args,
		      "--bluetooth-address-pcm", "bt_dev", "--input-device",
		      "card_in", "--bluetooth-input-address-pcm", "bt_mic",
		      "--period", "64", (char *)NULL);
		_exit(127);
	}
	wait_for_socket(path);
	return pid;
}

/* How many lines of the log of a daemon are exactly line. */
static int log_lines(const char *dir, const char *name, const char *line)
{
	char path[300];
	char text[256];
	int count = 0;
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s.log", dir, name);
	f = fopen(path, "r");
	if (!f)
		return 0;
	while (fgets(text, sizeof(text), f))
		count += strncmp(text, line, strlen(line)) == 0 &&
			 text[strlen(line)] == '\n';
	fclose(f);
	return count;
}

static bool wait_for_log(const char *dir, const char *name, const char *line,
			 int count)
{
	for (int i = 0; i < 150; i++) {
		if (log_lines(dir, name, line) >= count)
			return true;
		nap(20);
	}
	return false;
}

/* Starts a player on the daemon and keeps it running. */
static mg_ring *start_player(const char *dir, const char *name, int *player)
{
	static int16_t audio[2 * CHUNK];
	char path[300];
	mg_ring *ring;

	snprintf(path, sizeof(path), "%s/%s.sock", dir, name);
	ring = play(path, player);
	CHECK(ring != NULL);
	if (!ring)
		return NULL;
	for (size_t i = 0; i < 2 * (size_t)CHUNK; i++)
		audio[i] = 8000;
	CHECK(mg_ring_write(ring, audio, CHUNK) == CHUNK);
	atomic_store(&ring->running, 1);
	return ring;
}

/* The daemon plays on the card, moves to the Bluetooth PCM when a device is
 * ready, and back when it goes, without the player noticing. */
static void test_switch(const char *dir)
{
	fake_bt bt;
	mg_ring *ring;
	int player;
	int control;
	char path[300];
	pid_t daemon;

	bt_open(&bt, dir, "bt-switch.sock");
	daemon = start_logged(dir, "switch", bt.path, "bt_out");
	bt_send(&bt, SNAPSHOT_NONE);
	ring = start_player(dir, "switch", &player);
	snprintf(path, sizeof(path), "%s/switch.sock", dir);
	control = mg_proto_connect(path);
	CHECK(control >= 0);
	if (!ring || control < 0)
		return;
	CHECK(wait_for_log(dir, "switch", "Output: card_out", 1));
	CHECK(list(control).u.state.output_open == 1);

	/* a device that is only connecting is not played on yet */
	bt_send(&bt, SNAPSHOT_CONNECTING);
	nap(300);
	CHECK(log_lines(dir, "switch", "Output: bt_out") == 0);

	bt_send(&bt, SNAPSHOT_READY);
	CHECK(wait_for_log(dir, "switch", "Output: bt_out", 1));
	CHECK(list(control).u.state.output_open == 1);
	bt_send(&bt, SNAPSHOT_STREAMING); /* the same device, no change */
	nap(300);
	CHECK(log_lines(dir, "switch", "Output: bt_out") == 1);

	bt_send(&bt, SNAPSHOT_NONE);
	CHECK(wait_for_log(dir, "switch", "Output: card_out", 2));
	CHECK(list(control).u.state.output_open == 1);

	bt_send(&bt, SNAPSHOT_READY);
	CHECK(wait_for_log(dir, "switch", "Output: bt_out", 2));

	/* the daemon of the devices goes away: back to the card */
	close(bt.client);
	bt.client = -1;
	CHECK(wait_for_log(dir, "switch", "Output: card_out", 3));
	atomic_store(&ring->running, 0);
	stop(daemon);
	bt_close(&bt);
}

/* A file of five seconds of one constant, stereo S16: a microphone. */
static void write_microphone(const char *dir, const char *name, int16_t value)
{
	char path[300];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (!f)
		return;
	for (unsigned int i = 0; i < 2 * 48000u * 5u; i++)
		CHECK(fwrite(&value, sizeof(value), 1, f) == 1);
	fclose(f);
}

/* An application that records: its ring, started. */
static mg_ring *record(const char *path, int *fd)
{
	mg_msg request = {.version = MG_PROTO_VERSION,
			  .type = MG_MSG_CAPTURE,
			  .u.play = {FRAMES}};
	mg_msg reply = {0};
	int memory = -1;
	void *mapping;
	mg_ring *ring;

	*fd = mg_proto_connect(path);
	CHECK(*fd >= 0);
	CHECK(mg_proto_send(*fd, &request, -1) == 0);
	CHECK(mg_proto_recv(*fd, &reply, &memory) == 0);
	CHECK(reply.type == MG_MSG_ACCEPT && memory >= 0);
	if (memory < 0)
		return NULL;
	mapping = mmap(NULL, mg_ring_bytes(FRAMES), PROT_READ | PROT_WRITE,
		       MAP_SHARED, memory, 0);
	CHECK(mapping != MAP_FAILED);
	if (mapping == MAP_FAILED)
		return NULL;
	ring = mg_ring_attach(mapping, mg_ring_bytes(FRAMES));
	if (ring)
		atomic_store(&ring->running, 1);
	return ring;
}

/* Waits until a block of what the microphone gave is all value, dropping what
 * came before. */
static bool hear(mg_ring *ring, int16_t value)
{
	static int16_t block[2 * 480];

	for (int i = 0; i < 200; i++) {
		uint32_t got = mg_ring_read(ring, block, 480);

		if (got && block[0] == value &&
		    block[2 * (size_t)(got - 1)] == value)
			return true;
		nap(10);
	}
	return false;
}

static void choose_input(int control, int mode, const char *address)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_INPUT};
	mg_msg reply = {0};
	int memory = -1;

	request.u.input.mode = mode;
	if (address)
		snprintf(request.u.input.addr, sizeof(request.u.input.addr),
			 "%s", address);
	CHECK(mg_proto_send(control, &request, -1) == 0);
	CHECK(mg_proto_recv(control, &reply, &memory) == 0);
	CHECK(reply.type == MG_MSG_OK);
}

/* An application that records hears the microphone of the card, then the one
 * of a headset when a controller chooses it, and the card again while that
 * headset is not there or when asked. */
static void test_microphone(const char *dir)
{
	fake_bt bt;
	mg_ring *ring;
	int recorder;
	int control;
	char path[300];
	pid_t daemon;

	write_microphone(dir, "card.raw", 0x1111);
	write_microphone(dir, "bt.raw", 0x2222);
	bt_open(&bt, dir, "bt-mic.sock");
	daemon = start_logged(dir, "mic", bt.path, "bt_out");
	bt_send(&bt, SNAPSHOT_READY);
	snprintf(path, sizeof(path), "%s/mic.sock", dir);
	ring = record(path, &recorder);
	control = mg_proto_connect(path);
	CHECK(control >= 0);
	if (!ring || control < 0)
		return;
	CHECK(hear(ring, 0x1111));
	CHECK(wait_for_log(dir, "mic", "Input: card_in", 1));

	choose_input(control, MG_INPUT_DEVICE, "01020304050601");
	CHECK(
	    wait_for_log(dir, "mic", "Input: bt_mic:\"06:05:04:03:02:01\"", 1));
	CHECK(hear(ring, 0x2222));
	CHECK(list(control).u.state.input_mode == MG_INPUT_DEVICE);

	/* a device that is not there: the card */
	choose_input(control, MG_INPUT_DEVICE, "0A0B0C0D0E0F01");
	CHECK(wait_for_log(dir, "mic", "Input: card_in", 2));
	CHECK(hear(ring, 0x1111));

	choose_input(control, MG_INPUT_DEVICE, "01020304050601");
	CHECK(hear(ring, 0x2222));
	choose_input(control, MG_INPUT_CARD, NULL);
	CHECK(wait_for_log(dir, "mic", "Input: card_in", 3));
	CHECK(hear(ring, 0x1111));

	/* an application that stops recording lets the microphone go: it is
	 * opened again, and announced again only if it changed */
	atomic_store(&ring->running, 0);
	nap(2600);
	atomic_store(&ring->running, 1);
	CHECK(hear(ring, 0x1111));
	CHECK(log_lines(dir, "mic", "Input: card_in") == 3);
	stop(daemon);
	bt_close(&bt);
}

static void choose(int control, int mode, const char *address)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_OUTPUT};
	mg_msg reply = {0};
	int memory = -1;

	request.u.output.mode = mode;
	if (address)
		snprintf(request.u.output.addr, sizeof(request.u.output.addr),
			 "%s", address);
	CHECK(mg_proto_send(control, &request, -1) == 0);
	CHECK(mg_proto_recv(control, &reply, &memory) == 0);
	CHECK(reply.type == MG_MSG_OK);
}

/* A controller can keep the card with a headset ready, choose that headset by
 * its address (written the way people write it), and go back to automatic. A
 * device that is not there leaves the sound on the card. */
static void test_choose(const char *dir)
{
	fake_bt bt;
	mg_ring *ring;
	int player;
	int control;
	char path[300];
	pid_t daemon;

	bt_open(&bt, dir, "bt-choose.sock");
	daemon = start_logged(dir, "choose", bt.path, "bt_out");
	bt_send(&bt, SNAPSHOT_READY);
	ring = start_player(dir, "choose", &player);
	snprintf(path, sizeof(path), "%s/choose.sock", dir);
	control = mg_proto_connect(path);
	CHECK(control >= 0);
	if (!ring || control < 0)
		return;
	CHECK(wait_for_log(dir, "choose", "Output: bt_out", 1));

	choose(control, MG_OUTPUT_CARD, NULL);
	CHECK(wait_for_log(dir, "choose", "Output: card_out", 1));
	CHECK(list(control).u.state.output_mode == MG_OUTPUT_CARD);
	CHECK(list(control).u.state.output_open == 1);

	choose(control, MG_OUTPUT_DEVICE, "01020304050601");
	CHECK(wait_for_log(dir, "choose",
			   "Output: bt_dev:\"06:05:04:03:02:01\"", 1));
	CHECK(list(control).u.state.output_open == 1);

	/* a device that is not connected: the card, until it comes */
	choose(control, MG_OUTPUT_DEVICE, "0A0B0C0D0E0F01");
	CHECK(wait_for_log(dir, "choose", "Output: card_out", 2));
	CHECK(log_lines(dir, "choose",
			"Output: bt_dev:\"0F:0E:0D:0C:0B:0A\"") == 0);

	choose(control, MG_OUTPUT_AUTO, NULL);
	CHECK(wait_for_log(dir, "choose", "Output: bt_out", 2));
	CHECK(list(control).u.state.output_mode == MG_OUTPUT_AUTO);

	atomic_store(&ring->running, 0);
	stop(daemon);
	bt_close(&bt);
}

/* A Bluetooth PCM that cannot be opened leaves the sound on the card. */
static void test_fallback(const char *dir)
{
	fake_bt bt;
	mg_ring *ring;
	int player;
	pid_t daemon;

	bt_open(&bt, dir, "bt-fallback.sock");
	daemon = start_logged(dir, "fallback", bt.path, "no_such_pcm");
	bt_send(&bt, SNAPSHOT_READY);
	ring = start_player(dir, "fallback", &player);
	if (ring) {
		CHECK(wait_for_log(dir, "fallback", "Output: card_out", 1));
		CHECK(log_lines(dir, "fallback", "Output: no_such_pcm") == 0);
		atomic_store(&ring->running, 0);
	}
	stop(daemon);
	bt_close(&bt);
}

/* With --no-bluetooth the devices are never looked at. */
static void test_no_bluetooth(const char *dir)
{
	fake_bt bt;
	mg_ring *ring;
	int player;
	char conf[300];
	char path[300];
	char log[300];
	pid_t daemon;

	bt_open(&bt, dir, "bt-off.sock");
	snprintf(conf, sizeof(conf), "%s/alsa.conf", dir);
	snprintf(path, sizeof(path), "%s/off.sock", dir);
	snprintf(log, sizeof(log), "%s/off.log", dir);
	daemon = fork();
	if (daemon == 0) {
		if (!freopen(log, "w", stderr))
			_exit(126);
		setenv("ALSA_CONFIG_PATH", conf, 1);
		setenv("MIXER_BLUETOOTH_SOCKET", bt.path, 1);
		/* NOLINTNEXTLINE(clang-analyzer-optin.taint.GenericTaint) */
		execl(binary, binary, "--socket", path, "--device", "card_out",
		      "--bluetooth-device", "bt_out", "--no-bluetooth",
		      "--period", "64", (char *)NULL);
		_exit(127);
	}
	wait_for_socket(path);
	ring = start_player(dir, "off", &player);
	if (ring) {
		CHECK(wait_for_log(dir, "off", "Output: card_out", 1));
		/* nothing connected to the fake daemon, and it is not waited
		 * for */
		nap(1300);
		CHECK(accept4(bt.listener, NULL, NULL, SOCK_CLOEXEC) < 0 &&
		      errno == EAGAIN);
		atomic_store(&ring->running, 0);
	}
	stop(daemon);
	bt_close(&bt);
}

static void remove_sockets(const char *dir)
{
	static const char *const names[] = {"mixd",   "broken",	  "inherited",
					    "switch", "fallback", "off"};
	char path[256];

	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
		snprintf(path, sizeof(path), "%s/%s.sock", dir, names[i]);
		unlink(path);
		snprintf(path, sizeof(path), "%s/%s.log", dir, names[i]);
		unlink(path);
	}
	snprintf(path, sizeof(path), "%s/alsa.conf", dir);
	unlink(path);
	rmdir(dir);
}

int main(void)
{
	char dir[] = "/tmp/mg_mixd_XXXXXX";
	char absent[300];

	const char *given = getenv("MIXER_DAEMON_BIN");

	/* a copy: setenv below may invalidate what getenv returned */
	if (!given || strlen(given) >= sizeof(binary) || !mkdtemp(dir))
		return 2;
	memcpy(binary, given, strlen(given) + 1);
	/* the tests never talk to the bluetooth-daemon of the machine */
	snprintf(absent, sizeof(absent), "%s/absent.sock", dir);
	setenv("MIXER_BLUETOOTH_SOCKET", absent, 1);
	test_output(dir);
	test_no_card(dir);
	test_inherited(dir);
	test_switch(dir);
	test_choose(dir);
	test_microphone(dir);
	test_fallback(dir);
	test_no_bluetooth(dir);
	remove_sockets(dir);
	return check_finish(
	    "mixer-daemon: output opened and released, no-card "
	    "draining, inherited socket, bluetooth switching and choice, "
	    "microphone");
}
