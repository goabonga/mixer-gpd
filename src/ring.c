/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/ring.h"

#include <string.h>

static int16_t *samples(mg_ring *ring)
{
	return (int16_t *)(ring + 1);
}

static const int16_t *samples_const(const mg_ring *ring)
{
	return (const int16_t *)(ring + 1);
}

size_t mg_ring_bytes(uint32_t frames)
{
	return sizeof(mg_ring) + (size_t)frames * MG_RING_FRAME_BYTES;
}

mg_ring *mg_ring_init(void *memory, uint32_t frames)
{
	mg_ring *ring = memory;

	memset(memory, 0, mg_ring_bytes(frames));
	ring->frames = frames;
	atomic_store(&ring->magic, MG_RING_MAGIC);
	return ring;
}

mg_ring *mg_ring_attach(void *memory, size_t size)
{
	mg_ring *ring = memory;

	if (size < sizeof(*ring) ||
	    atomic_load(&ring->magic) != MG_RING_MAGIC || !ring->frames ||
	    size < mg_ring_bytes(ring->frames))
		return NULL;
	return ring;
}

uint32_t mg_ring_available(const mg_ring *ring)
{
	uint64_t consumed =
	    atomic_load_explicit(&ring->consumed, memory_order_relaxed);
	uint64_t written =
	    atomic_load_explicit(&ring->written, memory_order_acquire);

	return (uint32_t)(written - consumed);
}

uint32_t mg_ring_space(const mg_ring *ring)
{
	uint64_t written =
	    atomic_load_explicit(&ring->written, memory_order_relaxed);
	uint64_t consumed =
	    atomic_load_explicit(&ring->consumed, memory_order_acquire);

	return ring->frames - (uint32_t)(written - consumed);
}

uint32_t mg_ring_write(mg_ring *ring, const int16_t *source, uint32_t frames)
{
	uint32_t space = mg_ring_space(ring);
	uint64_t written;
	uint32_t start;
	uint32_t first;

	if (frames > space)
		frames = space;
	written = atomic_load_explicit(&ring->written, memory_order_relaxed);
	start = (uint32_t)(written % ring->frames);
	first = ring->frames - start;
	if (first > frames)
		first = frames;
	memcpy(samples(ring) + 2 * (size_t)start, source,
	       (size_t)first * MG_RING_FRAME_BYTES);
	if (frames > first)
		memcpy(samples(ring), source + 2 * (size_t)first,
		       (size_t)(frames - first) * MG_RING_FRAME_BYTES);
	atomic_store_explicit(&ring->written, written + frames,
			      memory_order_release);
	return frames;
}

uint32_t mg_ring_read(mg_ring *ring, int16_t *destination, uint32_t frames)
{
	uint32_t available = mg_ring_available(ring);
	uint64_t consumed;
	uint32_t start;
	uint32_t first;

	if (frames > available)
		frames = available;
	consumed = atomic_load_explicit(&ring->consumed, memory_order_relaxed);
	start = (uint32_t)(consumed % ring->frames);
	first = ring->frames - start;
	if (first > frames)
		first = frames;
	memcpy(destination, samples_const(ring) + 2 * (size_t)start,
	       (size_t)first * MG_RING_FRAME_BYTES);
	if (frames > first)
		memcpy(destination + 2 * (size_t)first, samples_const(ring),
		       (size_t)(frames - first) * MG_RING_FRAME_BYTES);
	atomic_store_explicit(&ring->consumed, consumed + frames,
			      memory_order_release);
	return frames;
}

uint32_t mg_ring_position(const mg_ring *ring)
{
	return (uint32_t)(atomic_load_explicit(&ring->consumed,
					       memory_order_acquire) %
			  ring->frames);
}
