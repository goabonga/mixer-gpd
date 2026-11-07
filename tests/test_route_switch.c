/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "check.h"
#include "mixer_gpd/route_switch.h"

#include <errno.h>
#include <stdint.h>

/* ld --wrap requires the reserved __wrap_ prefix. */
/* NOLINTBEGIN(bugprone-reserved-identifier) */
static int values[2] = {1, 1};
static int failure;

static int index_of(const snd_hctl_elem_t *e)
{
	return (int)(uintptr_t)e - 1;
}

int __wrap_snd_hctl_elem_info(snd_hctl_elem_t *e, snd_ctl_elem_info_t *info)
{
	(void)e;
	(void)info;
	return failure;
}

unsigned int __wrap_snd_ctl_elem_info_get_count(const snd_ctl_elem_info_t *info)
{
	(void)info;
	return 1;
}

snd_ctl_elem_type_t
__wrap_snd_ctl_elem_info_get_type(const snd_ctl_elem_info_t *info)
{
	(void)info;
	return SND_CTL_ELEM_TYPE_BOOLEAN;
}

int __wrap_snd_hctl_elem_read(snd_hctl_elem_t *e, snd_ctl_elem_value_t *value)
{
	snd_ctl_elem_value_set_boolean(value, 0, values[index_of(e)]);
	return failure;
}

int __wrap_snd_hctl_elem_write(snd_hctl_elem_t *e, snd_ctl_elem_value_t *value)
{
	if (failure)
		return failure;
	values[index_of(e)] = snd_ctl_elem_value_get_boolean(value, 0);
	return 0;
}

/* NOLINTEND(bugprone-reserved-identifier) */

int main(void)
{
	snd_hctl_elem_t *routes[2] = {(void *)(uintptr_t)1,
				      (void *)(uintptr_t)2};
	bool muted = false;

	CHECK(mg_routes_read(routes, &muted) == 0 && !muted);
	/* a hotkey writes the raw controls between two reads of the UI */
	values[0] = 0;
	values[1] = 0;
	CHECK(mg_routes_read(routes, &muted) == 0 && muted);
	CHECK(mg_routes_set(routes, false) == 0 && values[0] && values[1]);
	CHECK(mg_routes_read(routes, &muted) == 0 && !muted);
	CHECK(mg_routes_set(routes, true) == 0 && !values[0] && !values[1]);
	values[1] = 1;
	CHECK(mg_routes_read(routes, &muted) == 0 && !muted);
	failure = -EIO;
	CHECK(mg_routes_read(routes, &muted) == -EIO);
	CHECK(mg_routes_set(routes, false) == -EIO);
	failure = 0;
	routes[1] = NULL;
	CHECK(mg_routes_read(routes, &muted) == 0 && muted);
	routes[0] = NULL;
	CHECK(mg_routes_read(routes, &muted) == -ENOENT);
	return check_finish("route switch: stereo routes, writes and errors");
}
