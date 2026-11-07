/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/state.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static const char *const items[] = {"Off", "Left", "Right", "Left", "#Odd"};

static const char *item(void *context, unsigned int n)
{
	(void)context;
	return n < 5 ? items[n] : NULL;
}

/* Formats value, checks the text, parses it back and formats it again. */
static void roundtrip(snd_ctl_elem_type_t type, unsigned int count,
		      snd_ctl_elem_value_t *value, unsigned int n,
		      const char *expected)
{
	char text[256];
	char again[256];
	snd_ctl_elem_value_t *back;

	CHECK(mg_state_format(type, count, value, n, item, NULL, text,
			      sizeof(text)) == 0);
	CHECK(strcmp(text, expected) == 0);
	snd_ctl_elem_value_alloca(&back);
	CHECK(mg_state_parse(type, count, text, n, item, NULL, back) == 0);
	CHECK(mg_state_format(type, count, back, n, item, NULL, again,
			      sizeof(again)) == 0);
	CHECK(strcmp(again, expected) == 0);
}

static void test_formats(snd_ctl_elem_value_t *v)
{
	snd_ctl_elem_value_set_boolean(v, 0, 1);
	snd_ctl_elem_value_set_boolean(v, 1, 0);
	roundtrip(SND_CTL_ELEM_TYPE_BOOLEAN, 2, v, 0, "1\t0");
	snd_ctl_elem_value_set_integer(v, 0, -12);
	snd_ctl_elem_value_set_integer(v, 1, 39);
	roundtrip(SND_CTL_ELEM_TYPE_INTEGER, 2, v, 0, "-12\t39");
	snd_ctl_elem_value_set_integer64(v, 0, -5000000000LL);
	roundtrip(SND_CTL_ELEM_TYPE_INTEGER64, 1, v, 0, "-5000000000");
	snd_ctl_elem_value_set_byte(v, 0, 0x00);
	snd_ctl_elem_value_set_byte(v, 1, 0xab);
	snd_ctl_elem_value_set_byte(v, 2, 0x7f);
	roundtrip(SND_CTL_ELEM_TYPE_BYTES, 3, v, 0, "00ab7f");
}

/* Enumerated items are kept by name; a duplicated or '#'-prefixed name is kept
 * by number. */
static void test_enumerated(snd_ctl_elem_value_t *v)
{
	char text[256];

	snd_ctl_elem_value_set_enumerated(v, 0, 2);
	roundtrip(SND_CTL_ELEM_TYPE_ENUMERATED, 1, v, 5, "Right");
	snd_ctl_elem_value_set_enumerated(v, 0, 3);
	roundtrip(SND_CTL_ELEM_TYPE_ENUMERATED, 1, v, 5, "#3");
	snd_ctl_elem_value_set_enumerated(v, 0, 4);
	roundtrip(SND_CTL_ELEM_TYPE_ENUMERATED, 1, v, 5, "#4");
	/* the first of two equal names */
	snd_ctl_elem_value_set_enumerated(v, 0, 1);
	roundtrip(SND_CTL_ELEM_TYPE_ENUMERATED, 1, v, 5, "Left");
	/* no such item: by number */
	snd_ctl_elem_value_set_enumerated(v, 0, 9);
	CHECK(mg_state_format(SND_CTL_ELEM_TYPE_ENUMERATED, 1, v, 5, item, NULL,
			      text, sizeof(text)) == 0);
	CHECK(strcmp(text, "#9") == 0);
}

static void test_format_errors(snd_ctl_elem_value_t *v)
{
	char text[256];
	char small[4];

	snd_ctl_elem_value_set_integer(v, 0, 123456);
	CHECK(mg_state_format(SND_CTL_ELEM_TYPE_INTEGER, 1, v, 0, item, NULL,
			      small, sizeof(small)) == -ENOSPC);
	CHECK(mg_state_format(SND_CTL_ELEM_TYPE_IEC958, 1, v, 0, item, NULL,
			      text, sizeof(text)) == -ENOTSUP);
	CHECK(mg_state_format(SND_CTL_ELEM_TYPE_INTEGER, 0, v, 0, item, NULL,
			      text, sizeof(text)) == -EINVAL);
}

static void test_parse_errors(void)
{
	static const struct {
		snd_ctl_elem_type_t type;
		unsigned int count;
		unsigned int items;
		const char *text;
	} bad[] = {
	    {SND_CTL_ELEM_TYPE_BOOLEAN, 1, 0, "2"},
	    {SND_CTL_ELEM_TYPE_BOOLEAN, 1, 0, ""},
	    {SND_CTL_ELEM_TYPE_BOOLEAN, 2, 0, "1"},
	    {SND_CTL_ELEM_TYPE_BOOLEAN, 1, 0, "1\t0"},
	    {SND_CTL_ELEM_TYPE_INTEGER, 1, 0, "12x"},
	    {SND_CTL_ELEM_TYPE_INTEGER, 1, 0, "99999999999999999999"},
	    {SND_CTL_ELEM_TYPE_INTEGER64, 1, 0, "-"},
	    {SND_CTL_ELEM_TYPE_BYTES, 2, 0, "00a"},
	    {SND_CTL_ELEM_TYPE_BYTES, 1, 0, "zz"},
	    {SND_CTL_ELEM_TYPE_BYTES, 1, 0, "AB"},
	    {SND_CTL_ELEM_TYPE_ENUMERATED, 1, 5, "Middle"},
	    {SND_CTL_ELEM_TYPE_ENUMERATED, 1, 5, "#5"},
	    {SND_CTL_ELEM_TYPE_ENUMERATED, 1, 5, "#x"},
	    {SND_CTL_ELEM_TYPE_ENUMERATED, 1, 0, "Off"},
	    {SND_CTL_ELEM_TYPE_IEC958, 1, 0, "0"},
	};
	snd_ctl_elem_value_t *out;
	char zero[] = "0";
	char number[] = "#4";

	snd_ctl_elem_value_alloca(&out);
	for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		char copy[64];

		snprintf(copy, sizeof(copy), "%s", bad[i].text);
		CHECK(mg_state_parse(bad[i].type, bad[i].count, copy,
				     bad[i].items, item, NULL, out) < 0);
	}
	CHECK(mg_state_parse(SND_CTL_ELEM_TYPE_INTEGER, 0, zero, 0, item, NULL,
			     out) == -EINVAL);
	CHECK(mg_state_parse(SND_CTL_ELEM_TYPE_ENUMERATED, 1, number, 5, item,
			     NULL, out) == 0);
	CHECK(snd_ctl_elem_value_get_enumerated(out, 0) == 4);
}

int main(void)
{
	snd_ctl_elem_value_t *v;

	snd_ctl_elem_value_alloca(&v);
	test_formats(v);
	test_enumerated(v);
	test_format_errors(v);
	test_parse_errors();
	return check_finish(
	    "state text: every type, enumerated names, ambiguity, bad input");
}
