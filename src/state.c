/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/state.h"

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LINE_MAX_BYTES 8192
#define ITEM_NAME_MAX 128

typedef struct {
	char *at;
	size_t left;
} sink;

static int put(sink *s, const char *format, ...)
{
	va_list args;
	int n;

	va_start(args, format);
	n = vsnprintf(s->at, s->left, format, args);
	va_end(args);
	if (n < 0 || (size_t)n >= s->left)
		return -ENOSPC;
	s->at += n;
	s->left -= (size_t)n;
	return 0;
}

/* Whether another item before this one has the same name. */
static bool ambiguous(const char *name, unsigned int before, mg_item_name item,
		      void *context)
{
	for (unsigned int j = 0; j < before; j++) {
		const char *other = item(context, j);

		if (other && !strcmp(other, name))
			return true;
	}
	return false;
}

static int format_enumerated(sink *s, const char *sep, unsigned int v,
			     unsigned int items, mg_item_name name,
			     void *context)
{
	const char *found = (v < items && name) ? name(context, v) : NULL;
	char copy[ITEM_NAME_MAX] = "";

	if (found)
		snprintf(copy, sizeof(copy), "%s", found);
	/* An item that cannot be told from another by its name is kept by its
	 * number. */
	if (!found || !*copy || strpbrk(copy, "\t\n") || copy[0] == '#' ||
	    ambiguous(copy, v, name, context))
		return put(s, "%s#%u", sep, v);
	return put(s, "%s%s", sep, copy);
}

int mg_state_format(snd_ctl_elem_type_t type, unsigned int count,
		    const snd_ctl_elem_value_t *value, unsigned int items,
		    mg_item_name name, void *context, char *out, size_t size)
{
	sink s = {out, size};
	int rc = 0;

	if (!size || !count)
		return -EINVAL;
	out[0] = '\0';
	for (unsigned int i = 0; i < count && rc >= 0; i++) {
		const char *sep = i ? "\t" : "";

		switch (type) {
		case SND_CTL_ELEM_TYPE_BOOLEAN:
			rc = put(&s, "%s%d", sep,
				 snd_ctl_elem_value_get_boolean(value, i) ? 1
									  : 0);
			break;
		case SND_CTL_ELEM_TYPE_INTEGER:
			rc = put(&s, "%s%ld", sep,
				 snd_ctl_elem_value_get_integer(value, i));
			break;
		case SND_CTL_ELEM_TYPE_INTEGER64:
			rc = put(&s, "%s%lld", sep,
				 snd_ctl_elem_value_get_integer64(value, i));
			break;
		case SND_CTL_ELEM_TYPE_BYTES:
			rc = put(&s, "%02x",
				 snd_ctl_elem_value_get_byte(value, i));
			break;
		case SND_CTL_ELEM_TYPE_ENUMERATED:
			rc = format_enumerated(
			    &s, sep,
			    snd_ctl_elem_value_get_enumerated(value, i), items,
			    name, context);
			break;
		default:
			return -ENOTSUP;
		}
	}
	return rc;
}

static int hex(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

static int parse_bytes(unsigned int count, const char *text,
		       snd_ctl_elem_value_t *value)
{
	if (strlen(text) != 2 * (size_t)count)
		return -EINVAL;
	for (unsigned int i = 0; i < count; i++) {
		int high = hex(text[2 * (size_t)i]);
		int low = hex(text[2 * (size_t)i + 1]);

		if (high < 0 || low < 0)
			return -EINVAL;
		snd_ctl_elem_value_set_byte(value, i,
					    (unsigned char)(high * 16 + low));
	}
	return 0;
}

static int parse_enumerated(const char *field, unsigned int items,
			    mg_item_name name, void *context,
			    snd_ctl_elem_value_t *value, unsigned int i)
{
	unsigned int v = 0;

	if (field[0] == '#') {
		char *end;
		unsigned long n = strtoul(field + 1, &end, 10);

		if (errno || end == field + 1 || *end || n >= items)
			return -EINVAL;
		v = (unsigned int)n;
	} else {
		for (; v < items; v++) {
			const char *candidate = name ? name(context, v) : NULL;

			if (candidate && !strcmp(candidate, field))
				break;
		}
		if (v >= items)
			return -EINVAL;
	}
	snd_ctl_elem_value_set_enumerated(value, i, v);
	return 0;
}

static int parse_field(snd_ctl_elem_type_t type, char *field,
		       unsigned int items, mg_item_name name, void *context,
		       snd_ctl_elem_value_t *value, unsigned int i)
{
	char *end = NULL;

	errno = 0;
	switch (type) {
	case SND_CTL_ELEM_TYPE_BOOLEAN:
		if (strcmp(field, "0") != 0 && strcmp(field, "1") != 0)
			return -EINVAL;
		snd_ctl_elem_value_set_boolean(value, i, field[0] == '1');
		return 0;
	case SND_CTL_ELEM_TYPE_INTEGER: {
		long n = strtol(field, &end, 10);

		if (errno || end == field || *end)
			return -EINVAL;
		snd_ctl_elem_value_set_integer(value, i, n);
		return 0;
	}
	case SND_CTL_ELEM_TYPE_INTEGER64: {
		long long n = strtoll(field, &end, 10);

		if (errno || end == field || *end)
			return -EINVAL;
		snd_ctl_elem_value_set_integer64(value, i, n);
		return 0;
	}
	case SND_CTL_ELEM_TYPE_ENUMERATED:
		return parse_enumerated(field, items, name, context, value, i);
	default:
		return -ENOTSUP;
	}
}

int mg_state_parse(snd_ctl_elem_type_t type, unsigned int count, char *text,
		   unsigned int items, mg_item_name name, void *context,
		   snd_ctl_elem_value_t *value)
{
	if (!count)
		return -EINVAL;
	if (type == SND_CTL_ELEM_TYPE_BYTES)
		return parse_bytes(count, text, value);
	for (unsigned int i = 0; i < count; i++) {
		char *field = text;
		char *tab = strchr(text, '\t');
		int rc;

		if (i + 1 < count) {
			if (!tab)
				return -EINVAL;
			*tab = '\0';
			text = tab + 1;
		} else if (tab) {
			return -EINVAL;
		}
		rc = parse_field(type, field, items, name, context, value, i);
		if (rc < 0)
			return rc;
	}
	return 0;
}

typedef struct {
	snd_ctl_t *ctl;
	snd_ctl_elem_info_t *info;
} enum_items;

static const char *item_name(void *context, unsigned int item)
{
	enum_items *e = context;

	snd_ctl_elem_info_set_item(e->info, item);
	return snd_ctl_elem_info(e->ctl, e->info) < 0
		   ? NULL
		   : snd_ctl_elem_info_get_item_name(e->info);
}

/* Writes one control as a line; returns 1 if saved, 0 if skipped, -errno. */
static int save_control(snd_ctl_t *ctl, FILE *out, const snd_ctl_elem_id_t *id,
			snd_ctl_elem_info_t *info, snd_ctl_elem_value_t *value)
{
	snd_ctl_elem_type_t type;
	unsigned int count;
	unsigned int n;
	const char *label = snd_ctl_elem_id_get_name(id);
	enum_items items = {ctl, info};
	char text[LINE_MAX_BYTES];

	snd_ctl_elem_info_set_id(info, id);
	if (snd_ctl_elem_info(ctl, info) < 0 ||
	    !snd_ctl_elem_info_is_readable(info) ||
	    !snd_ctl_elem_info_is_writable(info) ||
	    snd_ctl_elem_info_is_volatile(info) || strpbrk(label, "\t\n"))
		return 0;
	type = snd_ctl_elem_info_get_type(info);
	count = snd_ctl_elem_info_get_count(info);
	snd_ctl_elem_value_set_id(value, id);
	if (snd_ctl_elem_read(ctl, value) < 0)
		return 0;
	/* The item names come last: asking for one changes info. */
	n = type == SND_CTL_ELEM_TYPE_ENUMERATED
		? snd_ctl_elem_info_get_items(info)
		: 0;
	if (mg_state_format(type, count, value, n, item_name, &items, text,
			    sizeof(text)) < 0) {
		fprintf(stderr, "mixer: not saved: %s (%s)\n", label,
			snd_ctl_elem_type_name(type));
		return 0;
	}
	if (fprintf(out, "%s\t%u\t%u\t%s\t%u\t%s\t%s\n",
		    snd_ctl_elem_iface_name(snd_ctl_elem_id_get_interface(id)),
		    snd_ctl_elem_id_get_device(id),
		    snd_ctl_elem_id_get_subdevice(id), label,
		    snd_ctl_elem_id_get_index(id), snd_ctl_elem_type_name(type),
		    text) < 0)
		return -EIO;
	return 1;
}

static int save(snd_ctl_t *ctl, FILE *out)
{
	snd_ctl_elem_list_t *list;
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_info_t *info;
	snd_ctl_elem_value_t *value;
	unsigned int total;
	int saved = 0;
	int rc;

	snd_ctl_elem_list_alloca(&list);
	rc = snd_ctl_elem_list(ctl, list);
	if (rc < 0)
		return rc;
	total = snd_ctl_elem_list_get_count(list);
	if (!total)
		return 0;
	rc = snd_ctl_elem_list_alloc_space(list, total);
	if (rc < 0)
		return rc;
	rc = snd_ctl_elem_list(ctl, list);
	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&value);
	for (unsigned int i = 0;
	     rc >= 0 && i < snd_ctl_elem_list_get_used(list); i++) {
		snd_ctl_elem_list_get_id(list, i, id);
		rc = save_control(ctl, out, id, info, value);
		if (rc > 0) {
			saved++;
			rc = 0;
		}
	}
	snd_ctl_elem_list_free_space(list);
	return rc < 0 ? rc : saved;
}

int mg_state_store(const char *card, const char *path)
{
	char temporary[4096];
	snd_ctl_t *ctl;
	FILE *out;
	int rc;

	if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >=
	    (int)sizeof(temporary))
		return -ENAMETOOLONG;
	rc = snd_ctl_open(&ctl, card, 0);
	if (rc < 0)
		return rc;
	out = fopen(temporary, "w");
	if (!out) {
		rc = -errno;
		snd_ctl_close(ctl);
		return rc;
	}
	fprintf(out, "# mixer state 1 %s\n", card);
	rc = save(ctl, out);
	if (rc >= 0 && (fflush(out) || fsync(fileno(out))))
		rc = -errno;
	if (fclose(out) && rc >= 0)
		rc = -errno;
	if (rc >= 0 && rename(temporary, path))
		rc = -errno;
	if (rc < 0)
		unlink(temporary);
	snd_ctl_close(ctl);
	return rc;
}

/* Cuts the next tab-separated word off cursor. */
static bool word(char **cursor, char **field)
{
	char *tab = strchr(*cursor, '\t');

	if (!tab)
		return false;
	*tab = '\0';
	*field = *cursor;
	*cursor = tab + 1;
	return true;
}

static int find_iface(const char *name)
{
	for (int i = 0; i <= SND_CTL_ELEM_IFACE_LAST; i++)
		if (!strcmp(snd_ctl_elem_iface_name((snd_ctl_elem_iface_t)i),
			    name))
			return i;
	return -1;
}

static int find_type(const char *name)
{
	for (int i = SND_CTL_ELEM_TYPE_NONE; i <= SND_CTL_ELEM_TYPE_LAST; i++)
		if (!strcmp(snd_ctl_elem_type_name((snd_ctl_elem_type_t)i),
			    name))
			return i;
	return -1;
}

static int number(const char *text, unsigned long *out)
{
	char *end;

	*out = strtoul(text, &end, 10);
	return *end ? -EINVAL : 0;
}

/* The fields of one saved line, as the control they designate. */
typedef struct {
	int interface;
	int kind;
	unsigned long device;
	unsigned long subdevice;
	unsigned long index;
	const char *label;
	char *values;
} saved_line;

static int split_line(char *line, saved_line *l)
{
	char *iface;
	char *device;
	char *subdevice;
	char *index;
	char *type;
	char *cursor = line;

	if (!word(&cursor, &iface) || !word(&cursor, &device) ||
	    !word(&cursor, &subdevice) || !word(&cursor, (char **)&l->label) ||
	    !word(&cursor, &index) || !word(&cursor, &type))
		return -EINVAL;
	l->interface = find_iface(iface);
	l->kind = find_type(type);
	l->values = cursor;
	if (l->interface < 0 || l->kind < 0 || number(device, &l->device) ||
	    number(subdevice, &l->subdevice) || number(index, &l->index))
		return -EINVAL;
	return 0;
}

/* label is set as soon as the line has one, for the caller's message. */
static int apply(snd_ctl_t *ctl, char *line, const char **label,
		 snd_ctl_elem_info_t *info, snd_ctl_elem_value_t *value)
{
	saved_line l = {0};
	snd_ctl_elem_id_t *id;
	enum_items names = {ctl, info};
	unsigned int items;
	int rc = split_line(line, &l);

	*label = l.label ? l.label : "?";
	if (rc < 0)
		return rc;
	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_id_set_interface(id, (snd_ctl_elem_iface_t)l.interface);
	snd_ctl_elem_id_set_device(id, (unsigned int)l.device);
	snd_ctl_elem_id_set_subdevice(id, (unsigned int)l.subdevice);
	snd_ctl_elem_id_set_name(id, l.label);
	snd_ctl_elem_id_set_index(id, (unsigned int)l.index);
	snd_ctl_elem_info_set_id(info, id);
	rc = snd_ctl_elem_info(ctl, info);
	if (rc < 0)
		return rc;
	if (snd_ctl_elem_info_get_type(info) != (snd_ctl_elem_type_t)l.kind)
		return -EINVAL;
	if (!snd_ctl_elem_info_is_writable(info))
		return -EPERM;
	items = l.kind == SND_CTL_ELEM_TYPE_ENUMERATED
		    ? snd_ctl_elem_info_get_items(info)
		    : 0;
	snd_ctl_elem_value_clear(value);
	snd_ctl_elem_value_set_id(value, id);
	rc = mg_state_parse((snd_ctl_elem_type_t)l.kind,
			    snd_ctl_elem_info_get_count(info), l.values, items,
			    item_name, &names, value);
	if (rc < 0)
		return rc;
	return snd_ctl_elem_write(ctl, value);
}

int mg_state_restore(const char *card, const char *path, unsigned int *skipped)
{
	FILE *in = fopen(path, "re");
	snd_ctl_t *ctl;
	snd_ctl_elem_info_t *info;
	snd_ctl_elem_value_t *value;
	char line[LINE_MAX_BYTES];
	int applied = 0;
	bool overlong = false;
	int rc;

	*skipped = 0;
	if (!in)
		return -errno;
	rc = snd_ctl_open(&ctl, card, 0);
	if (rc < 0) {
		fclose(in);
		return rc;
	}
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&value);
	while (fgets(line, sizeof(line), in)) {
		size_t length = strlen(line);
		bool complete = length && line[length - 1] == '\n';
		const char *label = "?";

		/* the tail of a line that was too long */
		if (overlong) {
			overlong = !complete;
			continue;
		}
		if (!complete) {
			overlong = !feof(in);
			(*skipped)++;
			fprintf(stderr,
				"mixer: skipped a line that is too long\n");
			continue;
		}
		line[length - 1] = '\0';
		if (!*line || *line == '#')
			continue;
		rc = apply(ctl, line, &label, info, value);
		if (rc < 0) {
			(*skipped)++;
			fprintf(stderr, "mixer: skipped %s: %s\n", label,
				snd_strerror(rc));
		} else {
			applied++;
		}
	}
	fclose(in);
	snd_ctl_close(ctl);
	return applied;
}
