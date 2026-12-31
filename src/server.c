/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/server.h"

#include "mixer_gpd/engine.h"
#include "mixer_gpd/proto.h"
#include "mixer_gpd/ring.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#define CLIENTS_MAX 32
#define FRAMES_MIN 256u
#define FRAMES_MAX 65536u
#define BLOCK_MAX 4096u
#define SAVED_HEADER "# mixer-daemon choices 1"
#define SAVED_LINE_MAX 256

typedef struct {
	int fd; /* < 0: free slot */
	int pid;
	bool player;
	bool capture; /* records: the daemon fills the ring */
	char id[MG_PROTO_ID_MAX];
	char name[MG_PROTO_NAME_MAX];
	int percent;
	bool muted;
	uint32_t gain;
	unsigned int output; /* the one that mixes it */
	/* only the servicing thread uses these: what a controller chose, and
	 * where it is heard */
	int mode;
	char address[MG_PROTO_ADDR_MAX];
	int plays;
	char plays_address[MG_PROTO_ADDR_MAX];
	mg_ring *ring;
	size_t size;
	mg_levels levels;
} client;

/* Volume, mute and output of a player id, kept after the player left. */
typedef struct {
	bool used;
	char id[MG_PROTO_ID_MAX];
	int percent;
	bool muted;
	int mode;
	char address[MG_PROTO_ADDR_MAX];
} remembered;

/*
 * Only the servicing thread writes the clients, the settings and the memory,
 * so it reads them freely. The PCM threads read the clients, and write their
 * gains and levels. The lock covers what one side writes and the other uses.
 */
struct mg_server {
	pthread_mutex_t lock;
	int listener;
	client clients[CLIENTS_MAX];
	remembered memory[MG_PROTO_CLIENTS_MAX];
	unsigned int next_memory;
	mg_levels mix[MG_SERVER_OUTPUTS]; /* what each output plays */
	bool output_open;
	int output_mode;
	char output_addr[MG_PROTO_ADDR_MAX];
	int input_mode;
	char input_addr[MG_PROTO_ADDR_MAX];
	bool unsaved; /* something mg_server_save() writes has changed */
};

static bool live_player(const client *c)
{
	return c->fd >= 0 && c->player;
}

static remembered *recall(mg_server *s, const char *id)
{
	for (unsigned int i = 0; i < MG_PROTO_CLIENTS_MAX; i++)
		if (s->memory[i].used && strcmp(s->memory[i].id, id) == 0)
			return &s->memory[i];
	return NULL;
}

/* A player nobody touched takes the place of none that was. */
static void remember(mg_server *s, const client *c)
{
	remembered *slot = recall(s, c->id);

	if (slot ? slot->percent == c->percent && slot->muted == c->muted &&
		       slot->mode == c->mode &&
		       strcmp(slot->address, c->address) == 0
		 : c->percent == 100 && !c->muted &&
		       c->mode == MG_OUTPUT_DEFAULT)
		return;
	if (!slot)
		slot = &s->memory[s->next_memory++ % MG_PROTO_CLIENTS_MAX];
	s->unsaved = true;
	slot->used = true;
	snprintf(slot->id, sizeof(slot->id), "%s", c->id);
	slot->percent = c->percent;
	slot->muted = c->muted;
	slot->mode = c->mode;
	memcpy(slot->address, c->address, sizeof(slot->address));
}

static void drop(mg_server *s, client *c)
{
	client gone = *c;

	if (c->player)
		remember(s, c);
	pthread_mutex_lock(&s->lock);
	*c = (client){.fd = -1};
	pthread_mutex_unlock(&s->lock);
	/* no PCM thread uses it any more */
	if (gone.ring)
		munmap(gone.ring, gone.size);
	close(gone.fd);
}

mg_server *mg_server_create(int listen_fd)
{
	mg_server *s = calloc(1, sizeof(*s));

	if (!s)
		return NULL;
	pthread_mutex_init(&s->lock, NULL);
	s->listener = listen_fd;
	for (int i = 0; i < CLIENTS_MAX; i++)
		s->clients[i].fd = -1;
	return s;
}

void mg_server_destroy(mg_server *s)
{
	if (!s)
		return;
	for (int i = 0; i < CLIENTS_MAX; i++)
		if (s->clients[i].fd >= 0)
			drop(s, &s->clients[i]);
	close(s->listener);
	pthread_mutex_destroy(&s->lock);
	free(s);
}

/* Name of the process of pid, or pid-N when /proc does not tell. */
static void process_name(int pid, char *name, size_t size)
{
	char path[48];
	char text[MG_PROTO_NAME_MAX] = "";
	size_t n = 0;
	FILE *f;

	snprintf(path, sizeof(path), "/proc/%d/comm", pid);
	f = fopen(path, "re");
	if (f) {
		n = fread(text, 1, sizeof(text) - 1, f);
		fclose(f);
	}
	text[n] = '\0';
	if (strchr(text, '\n'))
		*strchr(text, '\n') = '\0';
	if (n)
		snprintf(name, size, "%s", text);
	else
		snprintf(name, size, "pid-%d", pid);
}

static client *find_player(mg_server *s, const char *id)
{
	for (int i = 0; i < CLIENTS_MAX; i++)
		if (live_player(&s->clients[i]) &&
		    strcmp(s->clients[i].id, id) == 0)
			return &s->clients[i];
	return NULL;
}

static unsigned int count_players(const mg_server *s)
{
	unsigned int n = 0;

	for (int i = 0; i < CLIENTS_MAX; i++)
		if (live_player(&s->clients[i]))
			n++;
	return n;
}

static void refuse(client *c, int error)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_REFUSE};

	reply.u.refuse.error = error;
	mg_proto_send(c->fd, &reply, -1);
}

/* Creates the shared ring of a new player; returns its memfd or -errno. */
static int make_ring(client *c, uint32_t frames)
{
	size_t size = mg_ring_bytes(frames);
	int memory = memfd_create("mixer-ring", MFD_CLOEXEC);
	void *mapping;

	if (memory < 0)
		return -errno;
	if (ftruncate(memory, (off_t)size) < 0) {
		int error = errno;

		close(memory);
		return -error;
	}
	mapping =
	    mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memory, 0);
	if (mapping == MAP_FAILED) {
		int error = errno;

		close(memory);
		return -error;
	}
	c->ring = mg_ring_init(mapping, frames);
	c->size = size;
	return memory;
}

/* The smallest number unused by a connected player of that name. */
static void generate_id(mg_server *s, client *c)
{
	char name[MG_PROTO_NAME_MAX];

	snprintf(name, sizeof(name), "%s", c->name);
	for (int n = 1;; n++) {
		snprintf(c->id, sizeof(c->id), "%.24s-%d", name, n);
		if (!find_player(s, c->id))
			return;
	}
}

static void play(mg_server *s, client *c, const mg_msg *request)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_ACCEPT};
	uint32_t frames = request->u.play.frames;
	const remembered *known;
	int memory;

	if (c->player || count_players(s) >= MG_PROTO_CLIENTS_MAX) {
		refuse(c, EBUSY);
		return;
	}
	if (frames < FRAMES_MIN || frames > FRAMES_MAX) {
		refuse(c, EINVAL);
		return;
	}
	memory = make_ring(c, frames);
	if (memory < 0) {
		refuse(c, -memory);
		return;
	}
	process_name(c->pid, c->name, sizeof(c->name));
	generate_id(s, c);
	c->percent = 100;
	c->muted = false;
	c->mode = MG_OUTPUT_DEFAULT;
	known = recall(s, c->id);
	if (known) {
		c->percent = known->percent;
		c->muted = known->muted;
		c->mode = known->mode;
		memcpy(c->address, known->address, sizeof(c->address));
	}
	c->gain = c->muted ? 0 : mg_gain_from_percent(c->percent);
	pthread_mutex_lock(&s->lock);
	c->player = true;
	pthread_mutex_unlock(&s->lock);
	reply.u.accept.frames = frames;
	snprintf(reply.u.accept.id, sizeof(reply.u.accept.id), "%s", c->id);
	mg_proto_send(c->fd, &reply, memory);
	close(memory);
}

static void capture(mg_server *s, client *c, const mg_msg *request)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_ACCEPT};
	uint32_t frames = request->u.play.frames;
	int memory;

	if (c->player || c->capture) {
		refuse(c, EBUSY);
		return;
	}
	if (frames < FRAMES_MIN || frames > FRAMES_MAX) {
		refuse(c, EINVAL);
		return;
	}
	memory = make_ring(c, frames);
	if (memory < 0) {
		refuse(c, -memory);
		return;
	}
	pthread_mutex_lock(&s->lock);
	c->capture = true;
	pthread_mutex_unlock(&s->lock);
	reply.u.accept.frames = frames;
	snprintf(reply.u.accept.id, sizeof(reply.u.accept.id), "capture");
	mg_proto_send(c->fd, &reply, memory);
	close(memory);
}

/* The loudest of the outputs: they are heard apart, so they do not add up. */
static mg_level_reading take_mix(mg_server *s)
{
	mg_level_reading loudest = mg_levels_take(&s->mix[0]);

	for (unsigned int i = 1; i < MG_SERVER_OUTPUTS; i++) {
		mg_level_reading level = mg_levels_take(&s->mix[i]);

		loudest.rms_db = fmax(loudest.rms_db, level.rms_db);
		loudest.peak_db = fmax(loudest.peak_db, level.peak_db);
		loudest.clipped = loudest.clipped || level.clipped;
	}
	return loudest;
}

static void list(mg_server *s, client *c)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_STATE};
	mg_level_reading mix;

	pthread_mutex_lock(&s->lock);
	mix = take_mix(s);
	reply.u.state.clipped = mix.clipped;
	reply.u.state.rms_db = (float)mix.rms_db;
	reply.u.state.peak_db = (float)mix.peak_db;
	reply.u.state.output_open = s->output_open;
	reply.u.state.output_mode = s->output_mode;
	memcpy(reply.u.state.output_addr, s->output_addr, MG_PROTO_ADDR_MAX);
	reply.u.state.input_mode = s->input_mode;
	memcpy(reply.u.state.input_addr, s->input_addr, MG_PROTO_ADDR_MAX);
	for (int i = 0;
	     i < CLIENTS_MAX && reply.u.state.count < MG_PROTO_CLIENTS_MAX;
	     i++) {
		client *p = &s->clients[i];
		mg_level_reading level;
		mg_client_info *info;

		if (!live_player(p))
			continue;
		level = mg_levels_take(&p->levels);
		info = &reply.u.state.clients[reply.u.state.count++];
		snprintf(info->id, sizeof(info->id), "%s", p->id);
		snprintf(info->name, sizeof(info->name), "%s", p->name);
		info->pid = p->pid;
		info->percent = p->percent;
		info->muted = p->muted;
		info->rms_db = (float)level.rms_db;
		info->peak_db = (float)level.peak_db;
	}
	pthread_mutex_unlock(&s->lock);
	mg_proto_send(c->fd, &reply, -1);
}

static void set(mg_server *s, client *c, const mg_msg *request)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_OK};
	char id[MG_PROTO_ID_MAX];
	client *target;

	snprintf(id, sizeof(id), "%s", request->u.set.id);
	target = find_player(s, id);
	if (!target) {
		reply.type = MG_MSG_REFUSE;
		reply.u.refuse.error = ENOENT;
	} else {
		pthread_mutex_lock(&s->lock);
		if (request->u.set.percent >= 0)
			target->percent = request->u.set.percent > 100
					      ? 100
					      : request->u.set.percent;
		if (request->u.set.muted >= 0)
			target->muted = request->u.set.muted != 0;
		pthread_mutex_unlock(&s->lock);
		remember(s, target);
	}
	mg_proto_send(c->fd, &reply, -1);
}

static bool address_valid(const char *text)
{
	if (strnlen(text, MG_PROTO_ADDR_MAX) != MG_PROTO_ADDR_MAX - 1)
		return false;
	for (int i = 0; i < MG_PROTO_ADDR_MAX - 1; i++)
		if (!isxdigit((unsigned char)text[i]))
			return false;
	return true;
}

static void list_routes(mg_server *s, client *c)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_ROUTES};

	for (int i = 0;
	     i < CLIENTS_MAX && reply.u.routes.count < MG_PROTO_CLIENTS_MAX;
	     i++) {
		const client *p = &s->clients[i];
		mg_route_info *info;

		if (!live_player(p))
			continue;
		info = &reply.u.routes.apps[reply.u.routes.count++];
		memcpy(info->id, p->id, sizeof(info->id));
		info->mode = p->mode;
		memcpy(info->addr, p->address, sizeof(info->addr));
		info->plays = p->plays;
		memcpy(info->plays_addr, p->plays_address,
		       sizeof(info->plays_addr));
	}
	mg_proto_send(c->fd, &reply, -1);
}

/* The output of one application, kept with its volume. */
static void choose_app_output(mg_server *s, client *c, const mg_msg *request)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_OK};
	int mode = request->u.output.mode & ~MG_OUTPUT_OF_APP;
	char id[MG_PROTO_ID_MAX];
	client *target;

	snprintf(id, sizeof(id), "%.*s", MG_PROTO_ID_MAX - 1,
		 request->u.output.id);
	target = find_player(s, id);
	if (mode < MG_OUTPUT_CARD || mode > MG_OUTPUT_DEFAULT ||
	    (mode == MG_OUTPUT_DEVICE &&
	     !address_valid(request->u.output.addr))) {
		refuse(c, EINVAL);
		return;
	}
	if (!target) {
		refuse(c, ENOENT);
		return;
	}
	target->mode = mode;
	memset(target->address, 0, sizeof(target->address));
	if (mode == MG_OUTPUT_DEVICE)
		memcpy(target->address, request->u.output.addr,
		       MG_PROTO_ADDR_MAX - 1);
	remember(s, target);
	mg_proto_send(c->fd, &reply, -1);
}

static void choose_output(mg_server *s, client *c, const mg_msg *request)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_OK};
	int mode = request->u.output.mode;

	if (mode == MG_OUTPUT_LIST) {
		list_routes(s, c);
		return;
	}
	if (mode >= 0 && (mode & MG_OUTPUT_OF_APP)) {
		choose_app_output(s, c, request);
		return;
	}
	if (mode < MG_OUTPUT_AUTO || mode > MG_OUTPUT_DEVICE ||
	    (mode == MG_OUTPUT_DEVICE &&
	     !address_valid(request->u.output.addr))) {
		reply.type = MG_MSG_REFUSE;
		reply.u.refuse.error = EINVAL;
	} else {
		s->unsaved = true;
		s->output_mode = mode;
		memset(s->output_addr, 0, sizeof(s->output_addr));
		if (mode == MG_OUTPUT_DEVICE)
			memcpy(s->output_addr, request->u.output.addr,
			       MG_PROTO_ADDR_MAX - 1);
	}
	mg_proto_send(c->fd, &reply, -1);
}

static void choose_input(mg_server *s, client *c, const mg_msg *request)
{
	mg_msg reply = {.version = MG_PROTO_VERSION, .type = MG_MSG_OK};
	int mode = request->u.input.mode;

	if (mode < MG_INPUT_CARD || mode > MG_INPUT_DEVICE ||
	    (mode == MG_INPUT_DEVICE &&
	     !address_valid(request->u.input.addr))) {
		reply.type = MG_MSG_REFUSE;
		reply.u.refuse.error = EINVAL;
	} else {
		s->unsaved = true;
		s->input_mode = mode;
		memset(s->input_addr, 0, sizeof(s->input_addr));
		if (mode == MG_INPUT_DEVICE)
			memcpy(s->input_addr, request->u.input.addr,
			       MG_PROTO_ADDR_MAX - 1);
	}
	mg_proto_send(c->fd, &reply, -1);
}

static void handle(mg_server *s, client *c, const mg_msg *message)
{
	switch (message->type) {
	case MG_MSG_PLAY:
		play(s, c, message);
		break;
	case MG_MSG_LIST:
		list(s, c);
		break;
	case MG_MSG_SET:
		set(s, c, message);
		break;
	case MG_MSG_OUTPUT:
		choose_output(s, c, message);
		break;
	case MG_MSG_CAPTURE:
		capture(s, c, message);
		break;
	case MG_MSG_INPUT:
		choose_input(s, c, message);
		break;
	default:
		break;
	}
}

/* Accepts a connection in a free slot. The permissions of the socket decide
 * who may connect. */
static void accept_client(mg_server *s)
{
	int fd = accept4(s->listener, NULL, NULL, SOCK_CLOEXEC);
	int pid = 0;
	client *slot = NULL;

	if (fd < 0)
		return;
	for (int i = 0; i < CLIENTS_MAX && !slot; i++)
		if (s->clients[i].fd < 0)
			slot = &s->clients[i];
	if (!slot || mg_proto_peer(fd, &pid, NULL) < 0) {
		close(fd);
		return;
	}
	pthread_mutex_lock(&s->lock);
	*slot = (client){.fd = fd, .pid = pid};
	pthread_mutex_unlock(&s->lock);
}

static void receive(mg_server *s, client *c)
{
	mg_msg message;
	int attached = -1;
	int rc = mg_proto_recv(c->fd, &message, &attached);

	if (attached >= 0)
		close(attached);
	if (rc == 0)
		handle(s, c, &message);
	else if (rc != -EPROTO)
		drop(s, c);
}

void mg_server_service(mg_server *s)
{
	struct pollfd fds[CLIENTS_MAX + 1];
	int owner[CLIENTS_MAX + 1];
	unsigned int n = 0;

	fds[n] = (struct pollfd){s->listener, POLLIN, 0};
	owner[n++] = -1;
	for (int i = 0; i < CLIENTS_MAX; i++) {
		if (s->clients[i].fd < 0)
			continue;
		fds[n] = (struct pollfd){s->clients[i].fd, POLLIN, 0};
		owner[n++] = i;
	}
	if (poll(fds, n, 0) <= 0)
		return;
	for (unsigned int k = 0; k < n; k++) {
		if (!fds[k].revents)
			continue;
		if (owner[k] < 0)
			accept_client(s);
		else
			receive(s, &s->clients[owner[k]]);
	}
}

void mg_server_mix(mg_server *s, unsigned int output, int16_t *out,
		   uint32_t frames)
{
	int32_t accumulator[2 * BLOCK_MAX];
	int16_t block[2 * BLOCK_MAX];
	bool clipped = false;

	if (frames > BLOCK_MAX)
		frames = BLOCK_MAX;
	memset(accumulator, 0, sizeof(int32_t) * 2 * frames);
	pthread_mutex_lock(&s->lock);
	for (int i = 0; i < CLIENTS_MAX; i++) {
		client *c = &s->clients[i];
		uint32_t got;
		uint32_t target;
		mg_msg tick = {.version = MG_PROTO_VERSION,
			       .type = MG_MSG_TICK};

		if (!live_player(c) || c->output != output ||
		    !atomic_load(&c->ring->running))
			continue;
		memset(block, 0, sizeof(int16_t) * 2 * frames);
		got = mg_ring_read(c->ring, block, frames);
		if (got == 0) {
			atomic_fetch_add(&c->ring->underruns, 1);
			continue;
		}
		target = c->muted ? 0 : mg_gain_from_percent(c->percent);
		mg_levels_add(&c->levels, block, got, false);
		mg_mix_add(accumulator, block, frames, c->gain, target);
		c->gain = target;
		mg_proto_send(c->fd, &tick, -1);
	}
	mg_mix_finish(accumulator, out, frames, &clipped);
	mg_levels_add(&s->mix[output], out, frames, clipped);
	pthread_mutex_unlock(&s->lock);
}

unsigned int mg_server_running(const mg_server *s)
{
	unsigned int n = 0;

	for (int i = 0; i < CLIENTS_MAX; i++)
		if (live_player(&s->clients[i]) &&
		    atomic_load(&s->clients[i].ring->running))
			n++;
	return n;
}

unsigned int mg_server_players(const mg_server *s, mg_server_player *players,
			       unsigned int max)
{
	unsigned int n = 0;

	for (unsigned int i = 0; i < CLIENTS_MAX && n < max; i++) {
		const client *c = &s->clients[i];

		if (!live_player(c))
			continue;
		players[n++] = (mg_server_player){
		    .slot = i,
		    .running = atomic_load(&c->ring->running) != 0,
		    .output = c->output,
		    .id = c->id,
		    .mode = c->mode,
		    .address = c->address};
	}
	return n;
}

void mg_server_attach(mg_server *s, unsigned int slot, unsigned int output)
{
	pthread_mutex_lock(&s->lock);
	s->clients[slot].output = output;
	pthread_mutex_unlock(&s->lock);
}

void mg_server_note_place(mg_server *s, unsigned int slot, int mode,
			  const char *address)
{
	client *c = &s->clients[slot];

	c->plays = mode;
	memset(c->plays_address, 0, sizeof(c->plays_address));
	if (mode == MG_OUTPUT_DEVICE)
		snprintf(c->plays_address, sizeof(c->plays_address), "%s",
			 address);
}

unsigned int mg_server_player_output(const mg_server *s, unsigned int slot)
{
	return s->clients[slot].output;
}

void mg_server_detach(mg_server *s, unsigned int output)
{
	pthread_mutex_lock(&s->lock);
	for (int i = 0; i < CLIENTS_MAX; i++)
		if (live_player(&s->clients[i]) &&
		    s->clients[i].output == output)
			s->clients[i].output = 0;
	pthread_mutex_unlock(&s->lock);
}

void mg_server_set_output_open(mg_server *s, bool open)
{
	s->output_open = open;
}

unsigned int mg_server_descriptors(const mg_server *s, int *fds,
				   unsigned int max)
{
	unsigned int n = 0;

	if (n < max)
		fds[n++] = s->listener;
	for (int i = 0; i < CLIENTS_MAX && n < max; i++)
		if (s->clients[i].fd >= 0)
			fds[n++] = s->clients[i].fd;
	return n;
}

int mg_server_output(const mg_server *s, char *address)
{
	memcpy(address, s->output_addr, MG_PROTO_ADDR_MAX);
	return s->output_mode;
}

int mg_server_input(const mg_server *s, char *address)
{
	memcpy(address, s->input_addr, MG_PROTO_ADDR_MAX);
	return s->input_mode;
}

static bool live_capture(const client *c)
{
	return c->fd >= 0 && c->capture && atomic_load(&c->ring->running);
}

unsigned int mg_server_capturing(const mg_server *s)
{
	unsigned int n = 0;

	for (int i = 0; i < CLIENTS_MAX; i++)
		n += live_capture(&s->clients[i]);
	return n;
}

void mg_server_capture_feed(mg_server *s, const int16_t *frames, uint32_t count)
{
	mg_msg tick = {.version = MG_PROTO_VERSION, .type = MG_MSG_TICK};

	pthread_mutex_lock(&s->lock);
	for (int i = 0; i < CLIENTS_MAX; i++) {
		client *c = &s->clients[i];

		if (!live_capture(c))
			continue;
		mg_ring_write(c->ring, frames, count);
		mg_proto_send(c->fd, &tick, -1);
	}
	pthread_mutex_unlock(&s->lock);
}

bool mg_server_unsaved(const mg_server *s)
{
	return s->unsaved;
}

/* A place as a word of the file: the address of a device, or the name. */
static const char *place_word(const char *name, bool device,
			      const char *address)
{
	return device ? address : name;
}

static void write_choices(const mg_server *s, FILE *out)
{
	fprintf(out, SAVED_HEADER "\noutput\t%s\ninput\t%s\n",
		place_word(s->output_mode == MG_OUTPUT_CARD ? "card" : "auto",
			   s->output_mode == MG_OUTPUT_DEVICE, s->output_addr),
		place_word("card", s->input_mode == MG_INPUT_DEVICE,
			   s->input_addr));
	/* the oldest first, which is the first one replaced */
	for (unsigned int i = 0; i < MG_PROTO_CLIENTS_MAX; i++) {
		const remembered *app =
		    &s->memory[(s->next_memory + i) % MG_PROTO_CLIENTS_MAX];

		/* the name is last: it is the only word that can hold a tab */
		if (app->used)
			fprintf(out, "app\t%d\t%s\t%s\t%s\n", app->percent,
				app->muted ? "muted" : "on",
				place_word(app->mode == MG_OUTPUT_CARD
					       ? "card"
					       : "default",
					   app->mode == MG_OUTPUT_DEVICE,
					   app->address),
				app->id);
	}
}

int mg_server_save(mg_server *s, const char *path)
{
	char temporary[4096];
	FILE *out;
	int rc = 0;

	s->unsaved = false;
	if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >=
	    (int)sizeof(temporary))
		return -ENAMETOOLONG;
	out = fopen(temporary, "we");
	if (!out)
		return -errno;
	write_choices(s, out);
	if (fflush(out) || fsync(fileno(out)))
		rc = -errno;
	if (fclose(out) && rc == 0)
		rc = -errno;
	if (rc == 0 && rename(temporary, path))
		rc = -errno;
	if (rc < 0)
		unlink(temporary);
	return rc;
}

/* Reads the word of a place: name gives named, an address gives device. */
static bool read_place(const char *word, const char *name, int named,
		       int device, int *mode, char address[MG_PROTO_ADDR_MAX])
{
	if (strcmp(word, name) == 0) {
		*mode = named;
		return true;
	}
	if (!address_valid(word))
		return false;
	*mode = device;
	memcpy(address, word, MG_PROTO_ADDR_MAX);
	return true;
}

/* An application: its volume, its switch, its output and its name. */
static void read_app(mg_server *s, char *text)
{
	const char *percent = strsep(&text, "\t");
	const char *state = strsep(&text, "\t");
	const char *place = strsep(&text, "\t");
	remembered app = {.used = true};
	char *end;
	long value = strtol(percent, &end, 10);

	if (!text || !*text || strlen(text) >= sizeof(app.id) ||
	    end == percent || *end || value < 0 || value > 100 ||
	    recall(s, text) || s->next_memory >= MG_PROTO_CLIENTS_MAX)
		return;
	app.percent = (int)value;
	app.muted = strcmp(state, "muted") == 0;
	if (!app.muted && strcmp(state, "on") != 0)
		return;
	if (!read_place(place, "default", MG_OUTPUT_DEFAULT, MG_OUTPUT_DEVICE,
			&app.mode, app.address) &&
	    !read_place(place, "card", MG_OUTPUT_CARD, MG_OUTPUT_DEVICE,
			&app.mode, app.address))
		return;
	snprintf(app.id, sizeof(app.id), "%s", text);
	s->memory[s->next_memory++] = app;
}

int mg_server_load(mg_server *s, const char *path)
{
	char line[SAVED_LINE_MAX];
	FILE *in = fopen(path, "re");

	if (!in)
		return errno == ENOENT ? 0 : -errno;
	if (!fgets(line, sizeof(line), in) ||
	    strcmp(line, SAVED_HEADER "\n") != 0) {
		fclose(in);
		return -EINVAL;
	}
	while (fgets(line, sizeof(line), in)) {
		char *rest = line;
		char *end = strchr(line, '\n');
		const char *what;

		if (end)
			*end = '\0';
		what = strsep(&rest, "\t");
		if (!rest)
			continue;
		if (strcmp(what, "app") == 0)
			read_app(s, rest);
		else if (strcmp(what, "input") == 0)
			read_place(rest, "card", MG_INPUT_CARD, MG_INPUT_DEVICE,
				   &s->input_mode, s->input_addr);
		else if (strcmp(what, "output") == 0 &&
			 !read_place(rest, "auto", MG_OUTPUT_AUTO,
				     MG_OUTPUT_DEVICE, &s->output_mode,
				     s->output_addr))
			read_place(rest, "card", MG_OUTPUT_CARD,
				   MG_OUTPUT_DEVICE, &s->output_mode,
				   s->output_addr);
	}
	fclose(in);
	return 0;
}
