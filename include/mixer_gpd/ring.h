/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * Single-producer / single-consumer ring of S16_LE stereo frames, laid out
 * in memory shared between a player (the ALSA plugin, producer) and the
 * mixing daemon (consumer). A recording stream is the other way round: the
 * daemon produces and the plugin consumes. The counters are monotonic frame
 * totals, so a ring never needs resetting: a new stream gets a new ring.
 */

#ifndef MIXER_GPD_RING_H
#define MIXER_GPD_RING_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#define MG_RING_MAGIC 0x504d5231u
#define MG_RING_FRAME_BYTES 4u

typedef struct {
	_Atomic uint32_t magic;
	uint32_t frames;	    /* capacity */
	_Atomic uint32_t running;   /* the plugin: the stream was started */
	_Atomic uint32_t underruns; /* consumer: empty cycles while running */
	_Atomic uint64_t written;   /* producer: frames written */
	_Atomic uint64_t consumed;  /* consumer: frames read */
} mg_ring;

/* Bytes of shared memory for a ring of frames (header included). */
size_t mg_ring_bytes(uint32_t frames);

/* Formats memory of mg_ring_bytes(frames) bytes. */
mg_ring *mg_ring_init(void *memory, uint32_t frames);

/* Views memory shared by the other side; NULL if it is not a ring. */
mg_ring *mg_ring_attach(void *memory, size_t size);

/* Producer: free frames, and append up to frames (returns the number stored).
 */
uint32_t mg_ring_space(const mg_ring *ring);
uint32_t mg_ring_write(mg_ring *ring, const int16_t *source, uint32_t frames);

/* Consumer: frames waiting, and take up to frames (returns the number read). */
uint32_t mg_ring_available(const mg_ring *ring);
uint32_t mg_ring_read(mg_ring *ring, int16_t *destination, uint32_t frames);

/* Position of the consumer inside the buffer, in [0, frames). */
uint32_t mg_ring_position(const mg_ring *ring);

#endif /* MIXER_GPD_RING_H */
