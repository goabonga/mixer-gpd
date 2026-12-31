/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * ALSA control plugin "stub", for the tests: a card with one volume, Speaker,
 * so that the mixer runs without a sound card. ctl.x { type stub }
 */

#include <alsa/asoundlib.h>
#include <alsa/control_external.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NAME "Speaker Playback Volume"
#define LEVELS 40

typedef struct {
	snd_ctl_ext_t ext;
	long volume[2];
} stub;

static void stub_close(snd_ctl_ext_t *ext)
{
	free(ext->private_data);
}

static int stub_count(snd_ctl_ext_t *ext)
{
	(void)ext;
	return 1;
}

static int stub_list(snd_ctl_ext_t *ext, unsigned int offset,
		     snd_ctl_elem_id_t *id)
{
	(void)ext;
	if (offset)
		return -EINVAL;
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, NAME);
	return 0;
}

static snd_ctl_ext_key_t stub_find(snd_ctl_ext_t *ext,
				   const snd_ctl_elem_id_t *id)
{
	(void)ext;
	return strcmp(snd_ctl_elem_id_get_name(id), NAME) == 0
		   ? 0
		   : SND_CTL_EXT_KEY_NOT_FOUND;
}

static int stub_attribute(snd_ctl_ext_t *ext, snd_ctl_ext_key_t key, int *type,
			  unsigned int *access, unsigned int *count)
{
	(void)ext;
	(void)key;
	*type = SND_CTL_ELEM_TYPE_INTEGER;
	*access = SND_CTL_EXT_ACCESS_READWRITE;
	*count = 2;
	return 0;
}

static int stub_info(snd_ctl_ext_t *ext, snd_ctl_ext_key_t key, long *lowest,
		     long *highest, long *step)
{
	(void)ext;
	(void)key;
	*lowest = 0;
	*highest = LEVELS;
	*step = 1;
	return 0;
}

static int stub_read(snd_ctl_ext_t *ext, snd_ctl_ext_key_t key, long *value)
{
	stub *s = ext->private_data;

	(void)key;
	memcpy(value, s->volume, sizeof(s->volume));
	return 0;
}

static int stub_write(snd_ctl_ext_t *ext, snd_ctl_ext_key_t key, long *value)
{
	stub *s = ext->private_data;

	(void)key;
	memcpy(s->volume, value, sizeof(s->volume));
	return 1;
}

static void stub_subscribe(snd_ctl_ext_t *ext, int subscribe)
{
	(void)ext;
	(void)subscribe;
}

static int stub_event(snd_ctl_ext_t *ext, snd_ctl_elem_id_t *id,
		      unsigned int *mask)
{
	(void)ext;
	(void)id;
	(void)mask;
	return -EAGAIN;
}

static const snd_ctl_ext_callback_t callbacks = {
    .close = stub_close,
    .elem_count = stub_count,
    .elem_list = stub_list,
    .find_elem = stub_find,
    .get_attribute = stub_attribute,
    .get_integer_info = stub_info,
    .read_integer = stub_read,
    .write_integer = stub_write,
    .subscribe_events = stub_subscribe,
    .read_event = stub_event,
};

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wextra-semi"
#endif
SND_CTL_PLUGIN_DEFINE_FUNC(stub)
{
	stub *s = calloc(1, sizeof(*s));
	int rc;

	if (!s)
		return -ENOMEM;
	s->volume[0] = s->volume[1] = LEVELS / 2;
	s->ext.version = SND_CTL_EXT_VERSION;
	s->ext.poll_fd = -1;
	s->ext.callback = &callbacks;
	s->ext.private_data = s;
	snprintf(s->ext.id, sizeof(s->ext.id), "stub");
	snprintf(s->ext.name, sizeof(s->ext.name), "stub");
	rc = snd_ctl_ext_create(&s->ext, name, mode);
	if (rc < 0) {
		free(s);
		return rc;
	}
	*handlep = s->ext.handle;
	return 0;
}

SND_CTL_PLUGIN_SYMBOL(stub)
#ifdef __clang__
#pragma clang diagnostic pop
#endif
