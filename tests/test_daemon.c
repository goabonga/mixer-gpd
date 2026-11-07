/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/ring.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FRAMES 4800u
#define CHUNK 2400u

static const char *binary;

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

static void remove_sockets(const char *dir)
{
	static const char *const names[] = {"mixd", "broken", "inherited"};
	char path[256];

	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
		snprintf(path, sizeof(path), "%s/%s.sock", dir, names[i]);
		unlink(path);
	}
	rmdir(dir);
}

int main(void)
{
	char dir[] = "/tmp/mg_mixd_XXXXXX";

	binary = getenv("MIXER_DAEMON_BIN");
	if (!binary || !mkdtemp(dir))
		return 2;
	test_output(dir);
	test_no_card(dir);
	test_inherited(dir);
	remove_sockets(dir);
	return check_finish("mixer-daemon: output opened and released, no-card "
			    "draining, inherited socket");
}
