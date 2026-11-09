/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/client.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define TIMEOUT_US 200000L
#define RETRY_SECONDS 1

struct mg_client {
	char path[256];
	int fd;
	time_t failed;
};

mg_client *mg_client_create(const char *path)
{
	mg_client *client = calloc(1, sizeof(*client));

	if (!client)
		return NULL;
	client->fd = -1;
	if (path)
		snprintf(client->path, sizeof(client->path), "%s", path);
	else if (!mg_proto_path(client->path, sizeof(client->path)))
		client->path[0] = '\0';
	return client;
}

void mg_client_destroy(mg_client *client)
{
	if (!client)
		return;
	if (client->fd >= 0)
		close(client->fd);
	free(client);
}

static void fail(mg_client *client)
{
	if (client->fd >= 0)
		close(client->fd);
	client->fd = -1;
	client->failed = time(NULL);
}

static int connected(mg_client *client)
{
	struct timeval timeout = {0, TIMEOUT_US};
	int fd;

	if (client->fd >= 0)
		return 0;
	if (!client->path[0] ||
	    (client->failed && time(NULL) - client->failed < RETRY_SECONDS))
		return -ENOTCONN;
	fd = mg_proto_connect(client->path);
	if (fd < 0) {
		client->failed = time(NULL);
		return -ENOTCONN;
	}
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	client->fd = fd;
	return 0;
}

static int exchange(mg_client *client, const mg_msg *request, mg_msg *reply)
{
	int attached = -1;
	int rc = connected(client);

	if (rc < 0)
		return rc;
	rc = mg_proto_send(client->fd, request, -1);
	if (rc == 0)
		rc = mg_proto_recv(client->fd, reply, &attached);
	if (attached >= 0)
		close(attached);
	if (rc < 0) {
		fail(client);
		return (rc == -EAGAIN || rc == -EWOULDBLOCK) ? -ETIMEDOUT : rc;
	}
	return 0;
}

int mg_client_state(mg_client *client, mg_daemon_state *state)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_LIST};
	mg_msg reply = {0};
	int rc = exchange(client, &request, &reply);

	if (rc < 0)
		return rc;
	if (reply.type != MG_MSG_STATE) {
		fail(client);
		return -EPROTO;
	}
	state->count = reply.u.state.count > MG_PROTO_CLIENTS_MAX
			   ? MG_PROTO_CLIENTS_MAX
			   : reply.u.state.count;
	memcpy(state->clients, reply.u.state.clients, sizeof(state->clients));
	/* ids come off a socket: keep them strings */
	for (unsigned int i = 0; i < state->count; i++) {
		state->clients[i].id[MG_PROTO_ID_MAX - 1] = '\0';
		state->clients[i].name[MG_PROTO_NAME_MAX - 1] = '\0';
	}
	state->output_open = reply.u.state.output_open != 0;
	state->clipped = reply.u.state.clipped != 0;
	state->output_mode = reply.u.state.output_mode;
	memcpy(state->output_addr, reply.u.state.output_addr,
	       MG_PROTO_ADDR_MAX);
	state->output_addr[MG_PROTO_ADDR_MAX - 1] = '\0';
	state->input_mode = reply.u.state.input_mode;
	memcpy(state->input_addr, reply.u.state.input_addr, MG_PROTO_ADDR_MAX);
	state->input_addr[MG_PROTO_ADDR_MAX - 1] = '\0';
	state->rms_db = reply.u.state.rms_db;
	state->peak_db = reply.u.state.peak_db;
	return 0;
}

int mg_client_set(mg_client *client, const char *id, int percent, int muted)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_SET};
	mg_msg reply = {0};
	int rc;

	snprintf(request.u.set.id, sizeof(request.u.set.id), "%s", id);
	request.u.set.percent = percent;
	request.u.set.muted = muted;
	rc = exchange(client, &request, &reply);
	if (rc < 0)
		return rc;
	if (reply.type == MG_MSG_REFUSE)
		return -reply.u.refuse.error;
	return reply.type == MG_MSG_OK ? 0 : -EPROTO;
}

int mg_client_set_output(mg_client *client, int mode, const char *address)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_OUTPUT};
	mg_msg reply = {0};
	int rc;

	request.u.output.mode = mode;
	if (address)
		snprintf(request.u.output.addr, sizeof(request.u.output.addr),
			 "%s", address);
	rc = exchange(client, &request, &reply);
	if (rc < 0)
		return rc;
	if (reply.type == MG_MSG_REFUSE)
		return -reply.u.refuse.error;
	return reply.type == MG_MSG_OK ? 0 : -EPROTO;
}

int mg_client_set_input(mg_client *client, int mode, const char *address)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_INPUT};
	mg_msg reply = {0};
	int rc;

	request.u.input.mode = mode;
	if (address)
		snprintf(request.u.input.addr, sizeof(request.u.input.addr),
			 "%s", address);
	rc = exchange(client, &request, &reply);
	if (rc < 0)
		return rc;
	if (reply.type == MG_MSG_REFUSE)
		return -reply.u.refuse.error;
	return reply.type == MG_MSG_OK ? 0 : -EPROTO;
}
