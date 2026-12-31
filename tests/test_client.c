/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/client.h"
#include "mixer_gpd/ring.h"
#include "mixer_gpd/server.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static mg_server *server;
static atomic_bool stopping;

static void nap(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};

	nanosleep(&t, NULL);
}

static void *serve(void *unused)
{
	int16_t block[2 * 480];

	(void)unused;
	while (!atomic_load(&stopping)) {
		mg_server_service(server);
		mg_server_mix(server, 0, block, 480);
		nap(5);
	}
	return NULL;
}

static void start_server(const char *path, pthread_t *thread)
{
	int listener = mg_proto_listen(path);

	CHECK(listener >= 0);
	server = mg_server_create(listener);
	atomic_store(&stopping, false);
	CHECK(pthread_create(thread, NULL, serve, NULL) == 0);
}

static void stop_server(pthread_t thread)
{
	atomic_store(&stopping, true);
	pthread_join(thread, NULL);
	mg_server_destroy(server);
}

/* A running player producing sound; returns its ring. */
static mg_ring *start_player(const char *path, int *fd, mg_msg *reply)
{
	mg_msg play = {
	    .version = MG_PROTO_VERSION, .type = MG_MSG_PLAY, .u.play = {2048}};
	int memory = -1;
	void *mapping;
	mg_ring *ring;
	int16_t frames[2 * 256];

	*fd = mg_proto_connect(path);
	CHECK(*fd >= 0);
	CHECK(mg_proto_send(*fd, &play, -1) == 0);
	CHECK(mg_proto_recv(*fd, reply, &memory) == 0);
	CHECK(reply->type == MG_MSG_ACCEPT && memory >= 0);
	mapping = mmap(NULL, mg_ring_bytes(2048), PROT_READ | PROT_WRITE,
		       MAP_SHARED, memory, 0);
	CHECK(mapping != MAP_FAILED);
	ring = mg_ring_attach(mapping, mg_ring_bytes(2048));
	CHECK(ring != NULL);
	if (!ring)
		return NULL;
	for (size_t i = 0; i < 512; i++)
		frames[i] = 12000;
	atomic_store(&ring->running, 1);
	for (int i = 0; i < 20; i++) {
		mg_ring_write(ring, frames, 256);
		nap(10);
	}
	return ring;
}

/* The output of one application, set and read back. */
static void test_app_output(mg_client *client, const char *id)
{
	mg_daemon_state state;

	CHECK(mg_client_state(client, &state) == 0 && state.routes_known);
	CHECK(strcmp(state.routes[0].id, id) == 0);
	CHECK(state.routes[0].mode == MG_OUTPUT_DEFAULT);
	/* nobody drives the outputs of this server */
	CHECK(state.routes[0].plays == MG_OUTPUT_AUTO);
	CHECK(mg_client_set_app_output(client, id, MG_OUTPUT_DEVICE,
				       "0123456789ABCD") == 0);
	CHECK(mg_client_state(client, &state) == 0 &&
	      state.routes[0].mode == MG_OUTPUT_DEVICE &&
	      strcmp(state.routes[0].addr, "0123456789ABCD") == 0);
	CHECK(state.output_mode == MG_OUTPUT_AUTO);
	CHECK(mg_client_set_app_output(client, id, MG_OUTPUT_DEVICE, NULL) ==
	      -EINVAL);
	CHECK(mg_client_set_app_output(client, id, MG_OUTPUT_AUTO, NULL) ==
	      -EINVAL);
	CHECK(mg_client_set_app_output(client, "nobody-9", MG_OUTPUT_CARD,
				       NULL) == -ENOENT);
	CHECK(mg_client_set_app_output(client, id, MG_OUTPUT_DEFAULT, NULL) ==
	      0);
	CHECK(mg_client_state(client, &state) == 0 &&
	      state.routes[0].mode == MG_OUTPUT_DEFAULT &&
	      !state.routes[0].addr[0]);
}

/* A daemon that knows nothing of the outputs of the applications: it refuses
 * the modes it does not know. */
static void *serve_old(void *listener)
{
	int fd = accept4(*(int *)listener, NULL, NULL, SOCK_CLOEXEC);
	mg_msg request;

	while (mg_proto_recv(fd, &request, NULL) == 0) {
		mg_msg reply = {.version = MG_PROTO_VERSION,
				.type = MG_MSG_REFUSE};

		if (request.type == MG_MSG_LIST) {
			reply.type = MG_MSG_STATE;
			reply.u.state.count = 1;
			snprintf(reply.u.state.clients[0].id, MG_PROTO_ID_MAX,
				 "old-1");
		} else {
			reply.u.refuse.error = EINVAL;
		}
		mg_proto_send(fd, &reply, -1);
	}
	close(fd);
	return NULL;
}

static void test_old_daemon(const char *path)
{
	int listener = mg_proto_listen(path);
	mg_client *client = mg_client_create(path);
	mg_daemon_state state;
	pthread_t thread;

	CHECK(listener >= 0 && client != NULL);
	CHECK(pthread_create(&thread, NULL, serve_old, &listener) == 0);
	for (int i = 0; i < 3; i++)
		CHECK(mg_client_state(client, &state) == 0 &&
		      state.count == 1 && !state.routes_known);
	CHECK(mg_client_set_app_output(client, "old-1", MG_OUTPUT_CARD, NULL) ==
	      -EINVAL);
	mg_client_destroy(client);
	pthread_join(thread, NULL);
	close(listener);
	unlink(path);
}

int main(void)
{
	char dir[] = "/tmp/mg_client_XXXXXX";
	char path[256];
	mg_daemon_state state;
	mg_client *client;
	mg_msg reply;
	pthread_t thread;
	char id[MG_PROTO_ID_MAX];
	int player = -1;

	if (!mkdtemp(dir))
		return 1;
	snprintf(path, sizeof(path), "%s/daemon.sock", dir);

	/* Without a daemon the client reports it and does not hammer it. */
	client = mg_client_create(path);
	CHECK(client != NULL);
	CHECK(mg_client_state(client, &state) == -ENOTCONN);
	CHECK(mg_client_set(client, "x-1", 10, -1) == -ENOTCONN);
	CHECK(mg_client_set_output(client, MG_OUTPUT_CARD, NULL) == -ENOTCONN);
	CHECK(mg_client_set_input(client, MG_INPUT_CARD, NULL) == -ENOTCONN);
	start_server(path, &thread);
	/* retry only after a second */
	CHECK(mg_client_state(client, &state) == -ENOTCONN);
	nap(1100);
	CHECK(mg_client_state(client, &state) == 0);
	CHECK(state.count == 0 && !state.output_open);

	/* A player appears with its id; the client sets its volume and mute. */
	CHECK(start_player(path, &player, &reply) != NULL);
	CHECK(mg_client_state(client, &state) == 0 && state.count == 1);
	snprintf(id, sizeof(id), "%s", state.clients[0].id);
	CHECK(strcmp(id, reply.u.accept.id) == 0);
	CHECK(state.clients[0].percent == 100 && !state.clients[0].muted);
	CHECK(state.clients[0].pid == getpid());
	CHECK(state.clients[0].peak_db > -20 && state.peak_db > -20);
	CHECK(mg_client_set(client, id, 40, -1) == 0);
	CHECK(mg_client_set(client, id, -1, 1) == 0);
	CHECK(mg_client_state(client, &state) == 0);
	CHECK(state.clients[0].percent == 40 && state.clients[0].muted == 1);
	CHECK(mg_client_set(client, "nobody-9", 10, -1) == -ENOENT);

	/* The output the daemon was asked to play on is set and read back. */
	CHECK(state.output_mode == MG_OUTPUT_AUTO);
	CHECK(mg_client_set_output(client, MG_OUTPUT_CARD, NULL) == 0);
	CHECK(mg_client_state(client, &state) == 0 &&
	      state.output_mode == MG_OUTPUT_CARD);
	CHECK(mg_client_set_output(client, MG_OUTPUT_DEVICE,
				   "0123456789ABCD") == 0);
	CHECK(mg_client_state(client, &state) == 0 &&
	      state.output_mode == MG_OUTPUT_DEVICE &&
	      strcmp(state.output_addr, "0123456789ABCD") == 0);
	CHECK(mg_client_set_output(client, MG_OUTPUT_DEVICE, NULL) == -EINVAL);
	CHECK(mg_client_set_output(client, MG_OUTPUT_AUTO, NULL) == 0);

	test_app_output(client, id);

	/* The same for the microphone. */
	CHECK(state.input_mode == MG_INPUT_CARD);
	CHECK(mg_client_set_input(client, MG_INPUT_DEVICE, "0123456789ABCD") ==
	      0);
	CHECK(mg_client_state(client, &state) == 0 &&
	      state.input_mode == MG_INPUT_DEVICE &&
	      strcmp(state.input_addr, "0123456789ABCD") == 0);
	CHECK(mg_client_set_input(client, MG_INPUT_DEVICE, NULL) == -EINVAL);
	CHECK(mg_client_set_input(client, MG_INPUT_CARD, NULL) == 0);

	/* A daemon that goes away is noticed; the client reconnects when it is
	 * back. */
	stop_server(thread);
	CHECK(mg_client_state(client, &state) < 0);
	unlink(path);
	start_server(path, &thread);
	nap(1100);
	CHECK(mg_client_state(client, &state) == 0 && state.count == 0);
	stop_server(thread);
	mg_client_destroy(client);
	mg_client_destroy(NULL);
	close(player);
	unlink(path);
	test_old_daemon(path);
	rmdir(dir);
	return check_finish("client: state, volume and mute by id, missing "
			    "daemon, reconnection, output of an application, "
			    "older daemon");
}
