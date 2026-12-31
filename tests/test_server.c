/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/engine.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/ring.h"
#include "mixer_gpd/server.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define PERIOD 480u

typedef struct {
	int fd;
	mg_ring *ring;
	char id[MG_PROTO_ID_MAX];
} player;

static mg_server *server;

static void exchange(int fd, const mg_msg *request, mg_msg *reply,
		     int *attached)
{
	CHECK(mg_proto_send(fd, request, -1) == 0);
	mg_server_service(server);
	CHECK(mg_proto_recv(fd, reply, attached) == 0);
}

static player connect_player(const char *path, uint32_t frames, mg_msg *reply)
{
	player p = {mg_proto_connect(path), NULL, ""};
	mg_msg request = {.version = MG_PROTO_VERSION,
			  .type = MG_MSG_PLAY,
			  .u.play = {frames}};
	int memory = -1;

	CHECK(p.fd >= 0);
	mg_server_service(server); /* accept */
	exchange(p.fd, &request, reply, &memory);
	if (reply->type == MG_MSG_ACCEPT) {
		struct stat st = {0};
		void *mapping;

		CHECK(memory >= 0 && fstat(memory, &st) == 0);
		if (memory < 0 || st.st_size <= 0)
			return p;
		mapping = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE,
			       MAP_SHARED, memory, 0);
		CHECK(mapping != MAP_FAILED);
		p.ring = mg_ring_attach(mapping, (size_t)st.st_size);
		CHECK(p.ring != NULL);
		snprintf(p.id, sizeof(p.id), "%s", reply->u.accept.id);
		close(memory);
	}
	return p;
}

static void feed(player *p, int16_t value)
{
	int16_t frames[2 * PERIOD];

	for (size_t i = 0; i < 2 * (size_t)PERIOD; i++)
		frames[i] = value;
	CHECK(mg_ring_write(p->ring, frames, PERIOD) == PERIOD);
}

static void set(int fd, const char *id, int percent, int muted)
{
	mg_msg request = {.version = MG_PROTO_VERSION, .type = MG_MSG_SET};
	mg_msg reply;
	int memory;

	snprintf(request.u.set.id, sizeof(request.u.set.id), "%s", id);
	request.u.set.percent = percent;
	request.u.set.muted = muted;
	exchange(fd, &request, &reply, &memory);
	CHECK(reply.type == MG_MSG_OK);
}

static void feed_both(player *a, player *b, int16_t out[2 * PERIOD])
{
	feed(a, 10000);
	feed(b, 20000);
	mg_server_mix(server, 0, out, PERIOD);
}

static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");

	CHECK(f && fputs(text, f) >= 0);
	if (f)
		fclose(f);
}

/* What the controllers chose is read back by the next daemon. */
static void check_saved(const char *dir)
{
	char path[256];
	char state[256];
	char absent[300];
	char address[MG_PROTO_ADDR_MAX];
	char id[MG_PROTO_ID_MAX];
	mg_msg ask = {.version = MG_PROTO_VERSION, .type = MG_MSG_LIST};
	mg_msg choose = {.version = MG_PROTO_VERSION, .type = MG_MSG_OUTPUT};
	mg_msg reply;
	mg_server_player known;
	player p;
	int control;
	int memory;

	snprintf(path, sizeof(path), "%s/saved.sock", dir);
	snprintf(state, sizeof(state), "%s/choices", dir);
	snprintf(absent, sizeof(absent), "%s/absent/choices", dir);
	server = mg_server_create(mg_proto_listen(path));
	CHECK(mg_server_load(server, state) == 0 && !mg_server_unsaved(server));
	control = mg_proto_connect(path);
	mg_server_service(server);
	p = connect_player(path, 4800, &reply);
	snprintf(id, sizeof(id), "%s", p.id);
	/* an application that comes and goes untouched leaves nothing to write
	 */
	close(p.fd);
	mg_server_service(server);
	CHECK(!mg_server_unsaved(server));
	p = connect_player(path, 4800, &reply);
	set(control, id, 35, 1);
	CHECK(mg_server_unsaved(server));
	choose.u.output.mode = MG_OUTPUT_OF_APP | MG_OUTPUT_DEVICE;
	snprintf(choose.u.output.addr, sizeof(choose.u.output.addr), "%s",
		 "0123456789ABCD");
	snprintf(choose.u.output.id, sizeof(choose.u.output.id), "%s", id);
	exchange(control, &choose, &reply, &memory);
	CHECK(reply.type == MG_MSG_OK);
	choose.u.output.mode = MG_OUTPUT_CARD;
	exchange(control, &choose, &reply, &memory);
	choose.type = MG_MSG_INPUT;
	choose.u.input.mode = MG_INPUT_DEVICE;
	snprintf(choose.u.input.addr, sizeof(choose.u.input.addr), "%s",
		 "ABCDEF01234567");
	exchange(control, &choose, &reply, &memory);
	CHECK(reply.type == MG_MSG_OK);
	CHECK(mg_server_save(server, state) == 0 && !mg_server_unsaved(server));
	/* the same choice again changes nothing for an application */
	set(control, id, 35, 1);
	CHECK(!mg_server_unsaved(server));
	/* a directory that is not there: an error, told once */
	set(control, id, 36, 1);
	CHECK(mg_server_save(server, absent) == -ENOENT);
	CHECK(!mg_server_unsaved(server));
	close(p.fd);
	close(control);
	mg_server_destroy(server);

	server = mg_server_create(mg_proto_listen(path));
	CHECK(mg_server_load(server, state) == 0 && !mg_server_unsaved(server));
	CHECK(mg_server_output(server, address) == MG_OUTPUT_CARD);
	CHECK(mg_server_input(server, address) == MG_INPUT_DEVICE &&
	      strcmp(address, "ABCDEF01234567") == 0);
	control = mg_proto_connect(path);
	mg_server_service(server);
	p = connect_player(path, 4800, &reply);
	CHECK(strcmp(p.id, id) == 0);
	exchange(control, &ask, &reply, &memory);
	CHECK(reply.u.state.clients[0].percent == 35 &&
	      reply.u.state.clients[0].muted == 1);
	CHECK(mg_server_players(server, &known, 1) == 1 &&
	      known.mode == MG_OUTPUT_DEVICE &&
	      strcmp(known.address, "0123456789ABCD") == 0);
	close(p.fd);
	close(control);
	mg_server_destroy(server);

	/* lines that mean nothing are skipped, the others are read */
	write_file(state, "# mixer-daemon choices 1\n\noutput\nfuture\tx\n"
			  "output\tnowhere\ninput\t0123\n"
			  "app\napp\t50\napp\t50\ton\tcard\n"
			  "app\t101\ton\tcard\ta-1\n"
			  "app\tx\ton\tcard\ta-2\n"
			  "app\t50\tloud\tcard\ta-3\n"
			  "app\t50\ton\tauto\ta-4\n"
			  "app\t50\ton\tcard\t\n"
			  "output\tcard");
	server = mg_server_create(mg_proto_listen(path));
	CHECK(mg_server_load(server, state) == 0);
	CHECK(mg_server_output(server, address) == MG_OUTPUT_CARD);
	CHECK(mg_server_input(server, address) == MG_INPUT_CARD);
	/* a file that is something else is not read at all */
	write_file(state, "output\tauto\n");
	CHECK(mg_server_load(server, state) == -EINVAL);
	CHECK(mg_server_output(server, address) == MG_OUTPUT_CARD);
	mg_server_destroy(server);
	unlink(state);
	unlink(path);
}

int main(void)
{
	char dir[] = "/tmp/mg_server_XXXXXX";
	char path[256];
	char comm[32] = "";
	char expected[MG_PROTO_ID_MAX];
	int16_t out[2 * PERIOD];
	mg_msg reply;
	mg_msg tick;
	mg_msg ask = {.version = MG_PROTO_VERSION, .type = MG_MSG_LIST};
	int memory;
	int control;
	int listener;
	FILE *f;
	player a;
	player b;
	player bad;
	player c;
	unsigned int before;
	int expect;

	if (!mkdtemp(dir))
		return 1;
	snprintf(path, sizeof(path), "%s/daemon.sock", dir);
	listener = mg_proto_listen(path);
	CHECK(listener >= 0);
	server = mg_server_create(listener);
	f = fopen("/proc/self/comm", "r");
	CHECK(f && fgets(comm, sizeof(comm), f));
	if (f)
		fclose(f);
	if (strchr(comm, '\n'))
		*strchr(comm, '\n') = '\0';

	/* Two players get generated ids from the process name. */
	a = connect_player(path, 4800, &reply);
	b = connect_player(path, 4800, &reply);
	snprintf(expected, sizeof(expected), "%s-1", comm);
	CHECK(strcmp(a.id, expected) == 0);
	snprintf(expected, sizeof(expected), "%s-2", comm);
	CHECK(strcmp(b.id, expected) == 0);

	/* Bad ring sizes are refused. */
	bad = connect_player(path, 16, &reply);
	CHECK(reply.type == MG_MSG_REFUSE && reply.u.refuse.error == EINVAL);
	close(bad.fd);

	/* Players that did not start are not mixed; running ones are summed. */
	feed_both(&a, &b, out);
	CHECK(out[0] == 0 && mg_server_running(server) == 0);
	atomic_store(&a.ring->running, 1);
	atomic_store(&b.ring->running, 1);
	CHECK(mg_server_running(server) == 2);
	mg_server_mix(server, 0, out, PERIOD);
	CHECK(out[10] == 30000 && out[11] == 30000);
	CHECK(mg_proto_recv(a.fd, &tick, &memory) == 0 &&
	      tick.type == MG_MSG_TICK);

	/* The controller sets volumes and mutes by id. */
	control = mg_proto_connect(path);
	CHECK(control >= 0);
	mg_server_service(server);
	set(control, b.id, 50, -1);
	feed_both(&a, &b, out); /* the gain ramps during this period */
	feed_both(&a, &b, out);
	expect = 10000 + (int)(20000 * (double)mg_gain_from_percent(50) /
			       MG_GAIN_UNITY);
	CHECK(abs(out[100] - expect) <= 2);
	set(control, a.id, -1, 1);
	feed_both(&a, &b, out);
	feed_both(&a, &b, out);
	CHECK(abs(out[100] - (expect - 10000)) <= 2);
	{
		mg_msg unknown = {.version = MG_PROTO_VERSION,
				  .type = MG_MSG_SET,
				  .u.set = {"nobody-1", 10, -1}};

		exchange(control, &unknown, &reply, &memory);
		CHECK(reply.type == MG_MSG_REFUSE &&
		      reply.u.refuse.error == ENOENT);
	}

	/* LIST reports every player, its volume, mute and level, and the mix.
	 */
	mg_server_set_output_open(server, true);
	exchange(control, &ask, &reply, &memory);
	CHECK(reply.type == MG_MSG_STATE && reply.u.state.count == 2);
	CHECK(reply.u.state.output_open == 1);
	CHECK(strcmp(reply.u.state.clients[0].id, a.id) == 0);
	CHECK(reply.u.state.clients[0].muted == 1);
	CHECK(reply.u.state.clients[0].percent == 100);
	CHECK(reply.u.state.clients[1].percent == 50);
	CHECK(reply.u.state.clients[1].muted == 0);
	CHECK(reply.u.state.clients[1].pid == getpid());
	CHECK(reply.u.state.clients[1].peak_db > -60);
	CHECK(reply.u.state.rms_db > -60 && !reply.u.state.clipped);
	/* levels restart after each LIST */
	exchange(control, &ask, &reply, &memory);
	CHECK(reply.u.state.rms_db == -60);

	/* The controller chooses the output; LIST reports it and the caller
	 * reads it. */
	{
		char address[MG_PROTO_ADDR_MAX];
		mg_msg choose = {.version = MG_PROTO_VERSION,
				 .type = MG_MSG_OUTPUT};

		CHECK(mg_server_output(server, address) == MG_OUTPUT_AUTO);
		choose.u.output.mode = MG_OUTPUT_CARD;
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_OK);
		CHECK(mg_server_output(server, address) == MG_OUTPUT_CARD);
		choose.u.output.mode = MG_OUTPUT_DEVICE;
		snprintf(choose.u.output.addr, sizeof(choose.u.output.addr),
			 "%s", "0123456789aBcD");
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_OK);
		CHECK(mg_server_output(server, address) == MG_OUTPUT_DEVICE);
		CHECK(strcmp(address, "0123456789aBcD") == 0);
		exchange(control, &ask, &reply, &memory);
		CHECK(reply.u.state.output_mode == MG_OUTPUT_DEVICE);
		CHECK(strcmp(reply.u.state.output_addr, "0123456789aBcD") == 0);
		/* a mode out of range, a device without a valid address:
		 * refused, and what was chosen stays */
		choose.u.output.mode = 7;
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_REFUSE &&
		      reply.u.refuse.error == EINVAL);
		choose.u.output.mode = MG_OUTPUT_DEVICE;
		snprintf(choose.u.output.addr, sizeof(choose.u.output.addr),
			 "%s", "0123456789aBcZ");
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_REFUSE &&
		      reply.u.refuse.error == EINVAL);
		snprintf(choose.u.output.addr, sizeof(choose.u.output.addr),
			 "%s", "0123");
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_REFUSE);
		CHECK(mg_server_output(server, address) == MG_OUTPUT_DEVICE &&
		      strcmp(address, "0123456789aBcD") == 0);
		/* back to automatic forgets the address */
		choose.u.output.mode = MG_OUTPUT_AUTO;
		exchange(control, &choose, &reply, &memory);
		CHECK(mg_server_output(server, address) == MG_OUTPUT_AUTO &&
		      address[0] == '\0');
	}

	/* The controller chooses the microphone, like the output. */
	{
		char address[MG_PROTO_ADDR_MAX];
		mg_msg choose = {.version = MG_PROTO_VERSION,
				 .type = MG_MSG_INPUT};

		CHECK(mg_server_input(server, address) == MG_INPUT_CARD);
		choose.u.input.mode = MG_INPUT_DEVICE;
		snprintf(choose.u.input.addr, sizeof(choose.u.input.addr), "%s",
			 "0123456789aBcD");
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_OK);
		CHECK(mg_server_input(server, address) == MG_INPUT_DEVICE &&
		      strcmp(address, "0123456789aBcD") == 0);
		exchange(control, &ask, &reply, &memory);
		CHECK(reply.u.state.input_mode == MG_INPUT_DEVICE);
		CHECK(strcmp(reply.u.state.input_addr, "0123456789aBcD") == 0);
		choose.u.input.mode = 5;
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_REFUSE &&
		      reply.u.refuse.error == EINVAL);
		choose.u.input.mode = MG_INPUT_DEVICE;
		snprintf(choose.u.input.addr, sizeof(choose.u.input.addr), "%s",
			 "nothex");
		exchange(control, &choose, &reply, &memory);
		CHECK(reply.type == MG_MSG_REFUSE);
		CHECK(mg_server_input(server, address) == MG_INPUT_DEVICE);
		choose.u.input.mode = MG_INPUT_CARD;
		exchange(control, &choose, &reply, &memory);
		CHECK(mg_server_input(server, address) == MG_INPUT_CARD &&
		      address[0] == '\0');
	}

	/* An application that records gets a ring the daemon fills, once it has
	 * started its stream. It is not a player of the list. */
	{
		mg_msg record = {.version = MG_PROTO_VERSION,
				 .type = MG_MSG_CAPTURE,
				 .u.play = {1024}};
		int16_t heard[2 * PERIOD] = {0};
		int16_t mic[2 * PERIOD];
		int fd = mg_proto_connect(path);
		int ring_fd = -1;
		struct stat st = {0};
		mg_ring *ring = NULL;
		mg_msg got;

		for (int i = 0; i < 2 * (int)PERIOD; i++)
			mic[i] = (int16_t)(1000 + i);
		CHECK(fd >= 0);
		mg_server_service(server); /* accept */
		exchange(fd, &record, &got, &ring_fd);
		CHECK(got.type == MG_MSG_ACCEPT && ring_fd >= 0);
		CHECK(fstat(ring_fd, &st) == 0 && st.st_size > 0);
		if (ring_fd >= 0 && st.st_size > 0) {
			void *mapping = mmap(NULL, (size_t)st.st_size,
					     PROT_READ | PROT_WRITE, MAP_SHARED,
					     ring_fd, 0);

			CHECK(mapping != MAP_FAILED);
			ring = mg_ring_attach(mapping, (size_t)st.st_size);
			close(ring_fd);
		}
		CHECK(ring != NULL);
		if (ring) {
			CHECK(mg_server_capturing(server) == 0);
			/* not started: nothing is written */
			mg_server_capture_feed(server, mic, PERIOD);
			CHECK(mg_ring_available(ring) == 0);
			atomic_store(&ring->running, 1);
			CHECK(mg_server_capturing(server) == 1);
			mg_server_capture_feed(server, mic, PERIOD);
			CHECK(mg_ring_available(ring) == PERIOD);
			CHECK(mg_proto_recv(fd, &tick, &memory) == 0 &&
			      tick.type == MG_MSG_TICK);
			CHECK(mg_ring_read(ring, heard, PERIOD) == PERIOD);
			CHECK(memcmp(heard, mic, sizeof(heard)) == 0);
			/* a full ring loses what does not fit and nothing else
			 */
			for (int i = 0; i < 10; i++)
				mg_server_capture_feed(server, mic, PERIOD);
			CHECK(mg_ring_available(ring) == 1024);
			/* the list of applications does not show it */
			exchange(control, &ask, &reply, &memory);
			CHECK(reply.u.state.count == 2);
			/* once stopped it gets nothing more */
			atomic_store(&ring->running, 0);
			CHECK(mg_server_capturing(server) == 0);
		}
		/* the same peer cannot record twice (the ticks are still
		 * queued) */
		while (recv(fd, &got, sizeof(got), MSG_DONTWAIT) > 0)
			;
		exchange(fd, &record, &got, &ring_fd);
		CHECK(got.type == MG_MSG_REFUSE && got.u.refuse.error == EBUSY);
		close(fd);
		mg_server_service(server);
		fd = mg_proto_connect(path);
		mg_server_service(server);
		record.u.play.frames = 16;
		exchange(fd, &record, &got, &ring_fd);
		CHECK(got.type == MG_MSG_REFUSE &&
		      got.u.refuse.error == EINVAL);
		close(fd);
		mg_server_service(server);
	}

	/* A running player that starves counts an underrun and adds silence. */
	before = atomic_load(&a.ring->underruns);
	mg_server_mix(server, 0, out, PERIOD);
	CHECK(atomic_load(&a.ring->underruns) == before + 1 && out[0] == 0);

	/* A player that leaves frees its id; the next one gets it back with
	 * its settings. */
	{
		char gone[MG_PROTO_ID_MAX];

		snprintf(gone, sizeof(gone), "%s", b.id);
		close(b.fd);
		mg_server_service(server);
		exchange(control, &ask, &reply, &memory);
		CHECK(reply.u.state.count == 1);
		c = connect_player(path, 4800, &reply);
		CHECK(strcmp(c.id, gone) == 0);
		exchange(control, &ask, &reply, &memory);
		for (unsigned int i = 0; i < reply.u.state.count; i++)
			if (strcmp(reply.u.state.clients[i].id, gone) == 0)
				CHECK(reply.u.state.clients[i].percent == 50);
	}

	/* No more than MG_PROTO_CLIENTS_MAX players. */
	{
		player many[MG_PROTO_CLIENTS_MAX];
		unsigned int accepted = 2; /* a and c */
		player extra;

		for (unsigned int i = 0; accepted < MG_PROTO_CLIENTS_MAX;
		     i++, accepted++) {
			many[i] = connect_player(path, 512, &reply);
			CHECK(reply.type == MG_MSG_ACCEPT && many[i].ring);
		}
		extra = connect_player(path, 512, &reply);
		CHECK(reply.type == MG_MSG_REFUSE &&
		      reply.u.refuse.error == EBUSY);
		/* A peer sending garbage is ignored; one that leaves is
		 * dropped. */
		CHECK(write(extra.fd, "x", 1) == 1);
		mg_server_service(server);
		close(extra.fd);
	}
	close(control);
	mg_server_service(server);
	mg_server_destroy(server);
	unlink(path);
	check_saved(dir);
	rmdir(dir);
	return check_finish(
	    "server: ids, mixing, control, levels, memory, file and limits");
}
