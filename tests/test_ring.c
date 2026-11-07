/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/ring.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define FRAMES 64
#define TOTAL 200000u

static int failures;

#define CHECK(cond)                                                            \
	do {                                                                   \
		if (!(cond)) {                                                 \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, \
				__LINE__, #cond);                              \
			failures++;                                            \
		}                                                              \
	} while (0)

static mg_ring *shared;

static void *produce(void *unused)
{
	int16_t pair[2];
	uint32_t sent = 0;

	(void)unused;
	while (sent < TOTAL) {
		pair[0] = (int16_t)(sent & 0x7fff);
		pair[1] = (int16_t) - (int16_t)(sent & 0x7fff);
		if (mg_ring_write(shared, pair, 1))
			sent++;
	}
	return NULL;
}

static void test_wrap(void)
{
	void *memory = malloc(mg_ring_bytes(FRAMES));
	mg_ring *ring = mg_ring_init(memory, FRAMES);
	int16_t in[2 * FRAMES];
	int16_t out[2 * FRAMES];

	CHECK(mg_ring_attach(memory, mg_ring_bytes(FRAMES)) == ring);
	CHECK(!mg_ring_attach(memory, mg_ring_bytes(FRAMES) - 1));
	CHECK(!mg_ring_attach(memory, 4));
	CHECK(mg_ring_space(ring) == FRAMES);
	CHECK(mg_ring_available(ring) == 0 && mg_ring_position(ring) == 0);
	for (int i = 0; i < 2 * FRAMES; i++)
		in[i] = (int16_t)(i + 1);
	/* full: the extra frames are refused */
	CHECK(mg_ring_write(ring, in, 100) == FRAMES);
	CHECK(mg_ring_space(ring) == 0);
	CHECK(mg_ring_read(ring, out, 40) == 40);
	CHECK(mg_ring_position(ring) == 40 && mg_ring_space(ring) == 40);
	for (int i = 0; i < 80; i++)
		CHECK(out[i] == in[i]);
	/* wraps around the end of the buffer */
	CHECK(mg_ring_write(ring, in, 30) == 30);
	CHECK(mg_ring_read(ring, out, 100) == FRAMES - 40 + 30);
	for (int i = 0; i < 2 * (FRAMES - 40); i++)
		CHECK(out[i] == in[2 * 40 + i]);
	for (int i = 0; i < 60; i++)
		CHECK(out[2 * (FRAMES - 40) + i] == in[i]);
	CHECK(mg_ring_available(ring) == 0 && mg_ring_read(ring, out, 10) == 0);
	free(memory);
}

/* One producer thread and one consumer: every frame arrives, in order. */
static void test_threads(void)
{
	void *memory = malloc(mg_ring_bytes(FRAMES));
	pthread_t thread;
	uint32_t received = 0;
	int16_t pair[2 * 8];

	shared = mg_ring_init(memory, FRAMES);
	CHECK(pthread_create(&thread, NULL, produce, NULL) == 0);
	while (received < TOTAL) {
		uint32_t n = mg_ring_read(shared, pair, 8);

		for (uint32_t i = 0; i < n; i++, received++) {
			CHECK(pair[2 * i] == (int16_t)(received & 0x7fff));
			CHECK(pair[2 * i + 1] ==
			      (int16_t) - (int16_t)(received & 0x7fff));
		}
	}
	pthread_join(thread, NULL);
	free(memory);
}

int main(void)
{
	test_wrap();
	test_threads();
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	puts("ring: wrap-around, full/empty and threaded order passed");
	return 0;
}
