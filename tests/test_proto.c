/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/proto.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static char socket_dir[64];
static char socket_path[96];

static void test_path(void)
{
	char path[256];

	setenv("MIXER_SOCKET", socket_path, 1);
	CHECK(mg_proto_path(path, sizeof(path)) != NULL);
	CHECK(strcmp(path, socket_path) == 0);
	CHECK(mg_proto_path(path, 8) == NULL);
	unsetenv("MIXER_SOCKET");
	CHECK(mg_proto_path(path, sizeof(path)) != NULL);
	CHECK(strcmp(path, "/run/mixer/daemon.sock") == 0);
}

static void test_messages(int server, int client)
{
	int accepted = accept(server, NULL, NULL);
	int pid = 0;
	unsigned int uid = 0;
	int memory = memfd_create("ring", 0);
	mg_msg out = {MG_PROTO_VERSION, MG_MSG_ACCEPT,
		      .u.accept = {4800, "mpg123-1"}};
	mg_msg in;
	int received = -1;
	struct stat shared;
	int rc;
	int sent = 0;

	CHECK(accepted >= 0 && memory >= 0);
	if (accepted < 0 || memory < 0)
		return;
	CHECK(ftruncate(memory, 4096) == 0);
	CHECK(mg_proto_peer(accepted, &pid, &uid) == 0);
	CHECK(pid == getpid() && uid == getuid());

	/* A message travels whole, with a descriptor attached. */
	CHECK(mg_proto_send(accepted, &out, memory) == 0);
	CHECK(mg_proto_recv(client, &in, &received) == 0);
	CHECK(in.type == MG_MSG_ACCEPT && in.u.accept.frames == 4800);
	CHECK(strcmp(in.u.accept.id, "mpg123-1") == 0 && received >= 0);
	CHECK(received >= 0 && fstat(received, &shared) == 0 &&
	      shared.st_size == 4096);
	close(received);

	/* No attachment: the slot is -1; an unwanted descriptor is closed. */
	out.type = MG_MSG_TICK;
	CHECK(mg_proto_send(accepted, &out, -1) == 0);
	CHECK(mg_proto_recv(client, &in, &received) == 0);
	CHECK(in.type == MG_MSG_TICK && received == -1);
	CHECK(mg_proto_send(accepted, &out, memory) == 0);
	CHECK(mg_proto_recv(client, &in, NULL) == 0);

	/* Wrong version and wrong size are refused. */
	out.version = MG_PROTO_VERSION + 1;
	CHECK(mg_proto_send(accepted, &out, -1) == 0);
	CHECK(mg_proto_recv(client, &in, &received) == -EPROTO);
	CHECK(send(accepted, "short", 5, 0) == 5);
	CHECK(mg_proto_recv(client, &in, &received) == -EPROTO);

	/* A peer that never reads cannot block the sender. */
	out.version = MG_PROTO_VERSION;
	while (!(rc = mg_proto_send(accepted, &out, -1)) && sent < 100000)
		sent++;
	CHECK(rc == -EAGAIN && sent > 0);

	/* A closed peer is reported once what it queued has been read. */
	close(accepted);
	while ((rc = mg_proto_recv(client, &in, &received)) == 0)
		sent--;
	CHECK(rc == -ECONNRESET && sent == 0);
	close(memory);
}

static void remove_tree(void)
{
	char dir[sizeof(socket_path)];

	unlink(socket_path);
	snprintf(dir, sizeof(dir), "%s/dir", socket_dir);
	rmdir(dir);
	rmdir(socket_dir);
}

int main(void)
{
	struct stat st;
	int server;
	int again;
	int client;
	char missing[sizeof(socket_path)];

	snprintf(socket_dir, sizeof(socket_dir), "/tmp/mg_proto_XXXXXX");
	if (!mkdtemp(socket_dir)) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(socket_path, sizeof(socket_path), "%s/dir/daemon.sock",
		 socket_dir);
	snprintf(missing, sizeof(missing), "%s/missing", socket_dir);
	test_path();
	server = mg_proto_listen(socket_path);
	CHECK(server >= 0);
	CHECK(stat(socket_path, &st) == 0);
	CHECK((st.st_mode & 0777u) == 0600);
	/* a stale socket is replaced */
	again = mg_proto_listen(socket_path);
	CHECK(again >= 0);
	close(again);
	close(server);
	server = mg_proto_listen(socket_path);
	client = mg_proto_connect(socket_path);
	CHECK(server >= 0 && client >= 0);
	if (server >= 0 && client >= 0)
		test_messages(server, client);
	CHECK(mg_proto_connect(missing) < 0);
	close(client);
	close(server);
	remove_tree();
	return check_finish(
	    "proto: path, listen, descriptors, peer and bad messages");
}
