/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/route_switch.h"

#include <errno.h>

#define ROUTE_VALUES_MAX 128u

static int read_route(snd_hctl_elem_t *route, snd_ctl_elem_value_t *value,
		      unsigned int *count)
{
	snd_ctl_elem_info_t *info;
	int rc;

	snd_ctl_elem_info_alloca(&info);
	rc = snd_hctl_elem_info(route, info);
	if (rc < 0)
		return rc;
	*count = snd_ctl_elem_info_get_count(info);
	if (snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_BOOLEAN ||
	    !*count || *count > ROUTE_VALUES_MAX)
		return -ENOTSUP;
	return snd_hctl_elem_read(route, value);
}

int mg_routes_read(snd_hctl_elem_t *const routes[2], bool *muted)
{
	bool any = false;
	bool on = false;

	for (int i = 0; i < 2; i++) {
		snd_ctl_elem_value_t *value;
		unsigned int count;
		int rc;

		if (!routes[i])
			continue;
		snd_ctl_elem_value_alloca(&value);
		rc = read_route(routes[i], value, &count);
		if (rc < 0)
			return rc;
		any = true;
		for (unsigned int c = 0; c < count; c++)
			if (snd_ctl_elem_value_get_boolean(value, c))
				on = true;
	}
	if (!any)
		return -ENOENT;
	*muted = !on;
	return 0;
}

int mg_routes_set(snd_hctl_elem_t *const routes[2], bool muted)
{
	bool any = false;

	for (int i = 0; i < 2; i++) {
		snd_ctl_elem_value_t *value;
		unsigned int count;
		int rc;

		if (!routes[i])
			continue;
		snd_ctl_elem_value_alloca(&value);
		rc = read_route(routes[i], value, &count);
		if (rc < 0)
			return rc;
		for (unsigned int c = 0; c < count; c++)
			snd_ctl_elem_value_set_boolean(value, c, !muted);
		rc = snd_hctl_elem_write(routes[i], value);
		if (rc < 0)
			return rc;
		any = true;
	}
	return any ? 0 : -ENOENT;
}
