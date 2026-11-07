/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* Saving and restoring the writable controls of a sound card as text. */

#ifndef MIXER_GPD_STATE_H
#define MIXER_GPD_STATE_H

#include <alsa/asoundlib.h>
#include <stddef.h>

/* Name of item number item of an enumerated control, or NULL. */
typedef const char *(*mg_item_name)(void *context, unsigned int item);

/* The count values of a control as tab-separated text (bytes as one hex). */
int mg_state_format(snd_ctl_elem_type_t type, unsigned int count,
		    const snd_ctl_elem_value_t *value, unsigned int items,
		    mg_item_name name, void *context, char *out, size_t size);

/* The inverse of mg_state_format; text is modified. */
int mg_state_parse(snd_ctl_elem_type_t type, unsigned int count, char *text,
		   unsigned int items, mg_item_name name, void *context,
		   snd_ctl_elem_value_t *value);

/*
 * Saves every writable control of the card to path, replacing it atomically:
 * returns how many, or -errno.
 */
int mg_state_store(const char *card, const char *path);

/*
 * Writes the controls of path back to the card: returns how many, or -errno.
 * Controls that no longer exist or refuse the value are skipped and counted
 * in skipped.
 */
int mg_state_restore(const char *card, const char *path, unsigned int *skipped);

#endif /* MIXER_GPD_STATE_H */
