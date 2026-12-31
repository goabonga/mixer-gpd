/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/config.h"

#include "mixer_gpd/toml_bridge.h"

#include <ctui/terminal.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <ncurses.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define CONFIG_FILE "mixer-gpd/config.toml"
#define CONFIG_MAX 65536
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
	const char *name;
	const char *defaults[MG_BINDING_KEYS];
} action_spec;

static const action_spec actions[MG_ACT_COUNT] = {
    [MG_ACT_HELP] = {"help", {"F1", "?"}},
    [MG_ACT_QUIT] = {"quit", {"q"}},
    [MG_ACT_OUTPUT_PAGE] = {"output_page", {"1"}},
    [MG_ACT_INPUT_PAGE] = {"input_page", {"2"}},
    [MG_ACT_SWITCH_PAGE] = {"switch_page", {"Tab"}},
    [MG_ACT_UP] = {"up", {"Up"}},
    [MG_ACT_DOWN] = {"down", {"Down"}},
    [MG_ACT_VOLUME_UP] = {"volume_up", {"+", "Right"}},
    [MG_ACT_VOLUME_DOWN] = {"volume_down", {"-", "Left"}},
    [MG_ACT_MUTE] = {"mute", {"m"}},
    [MG_ACT_DEVICE] = {"device", {"o"}},
    [MG_ACT_CHECKBOX] = {"checkbox", {"Space"}},
    [MG_ACT_REDRAW] = {"redraw", {"Ctrl+L"}},
};

/* The code curses gives for the keys that have several. */
static int normalize(int key)
{
	if (key == 127)
		return KEY_BACKSPACE;
	if (key == KEY_ENTER || key == '\r')
		return '\n';
	return key;
}

int mg_config_key(const char *name)
{
	static const struct {
		const char *name;
		int code;
	} special[] = {
	    {"Backspace", KEY_BACKSPACE},
	    {"Delete", KEY_DC},
	    {"Enter", '\n'},
	    {"Tab", '\t'},
	    {"Space", ' '},
	    {"Left", KEY_LEFT},
	    {"Right", KEY_RIGHT},
	    {"Up", KEY_UP},
	    {"Down", KEY_DOWN},
	    {"Home", KEY_HOME},
	    {"End", KEY_END},
	    {"PageUp", KEY_PPAGE},
	    {"PageDown", KEY_NPAGE},
	};
	size_t n = strlen(name);

	if (n == 6 && !strncasecmp(name, "Ctrl+", 5)) {
		unsigned char c = (unsigned char)name[5];

		if (c >= 'a' && c <= 'z')
			c = (unsigned char)(c - 'a' + 'A');
		if (c >= 'A' && c <= 'Z')
			return c - 'A' + 1;
	}
	if ((name[0] == 'F' || name[0] == 'f') && n >= 2) {
		char *end;
		long f = strtol(name + 1, &end, 10);

		if (!*end && f >= 1 && f <= 24)
			return KEY_F((int)f);
	}
	for (size_t i = 0; i < COUNT(special); i++)
		if (!strcasecmp(name, special[i].name))
			return special[i].code;
	if (n == 1 && name[0] > 32 && name[0] <= 126)
		return (unsigned char)name[0];
	return -1;
}

/* Adds the key called name to a binding and to its label. */
static bool add_key(mg_binding *b, const char *name)
{
	int key = mg_config_key(name);
	size_t n = strlen(name);
	size_t used = strlen(b->label);

	if (key < 0 || b->count == MG_BINDING_KEYS ||
	    used + n + 4 >= sizeof(b->label))
		return false;
	key = normalize(key);
	for (size_t i = 0; i < b->count; i++)
		if (b->keys[i] == key)
			return false;
	if (used) {
		memcpy(b->label + used, " / ", 3);
		used += 3;
	}
	memcpy(b->label + used, name, n + 1);
	b->keys[b->count++] = key;
	return true;
}

void mg_config_default(mg_config *c)
{
	memset(c, 0, sizeof(*c));
	c->palette = ctui_palette_default();
	c->foreground = -1;
	c->background = -1;
	for (size_t i = 0; i < MG_ACT_COUNT; i++)
		for (size_t j = 0;
		     j < MG_BINDING_KEYS && actions[i].defaults[j]; j++)
			add_key(&c->bindings[i], actions[i].defaults[j]);
}

mg_action mg_config_action(const mg_config *c, int key)
{
	key = normalize(key);
	for (size_t a = 0; a < MG_ACT_COUNT; a++)
		for (size_t i = 0; i < c->bindings[a].count; i++)
			if (c->bindings[a].keys[i] == key)
				return (mg_action)a;
	return MG_ACT_COUNT;
}

static bool failure(char *error, size_t cap, const char *key,
		    const char *message)
{
	snprintf(error, cap, "%s: %s", key, message);
	return false;
}

static struct json_object *field(struct json_object *table, const char *name)
{
	struct json_object *value = NULL;

	if (table && json_object_is_type(table, json_type_object))
		json_object_object_get_ex(table, name, &value);
	return value;
}

/* A string without a NUL inside. */
static bool valid_string(struct json_object *value)
{
	return value && json_object_is_type(value, json_type_string) &&
	       strlen(json_object_get_string(value)) ==
		   (size_t)json_object_get_string_len(value);
}

/* The keys of one action: a shortcut, or a list of them. */
static bool binding(mg_binding *b, const char *key, struct json_object *value,
		    char *error, size_t cap)
{
	memset(b, 0, sizeof(*b));
	if (valid_string(value)) {
		if (!add_key(b, json_object_get_string(value)))
			return failure(error, cap, key, "invalid shortcut");
	} else if (value && json_object_is_type(value, json_type_array)) {
		for (size_t j = 0; j < json_object_array_length(value); j++) {
			struct json_object *entry =
			    json_object_array_get_idx(value, j);

			if (!valid_string(entry) ||
			    !add_key(b, json_object_get_string(entry)))
				return failure(error, cap, key,
					       "expected up to four distinct "
					       "shortcut strings");
		}
	} else {
		return failure(error, cap, key,
			       "expected a shortcut string or array");
	}
	if (!b->count)
		snprintf(b->label, sizeof(b->label), "Disabled");
	return true;
}

static bool bindings(mg_config *c, struct json_object *table, char *error,
		     size_t cap)
{
	if (!table)
		return true;
	if (!json_object_is_type(table, json_type_object))
		return failure(error, cap, "keybindings", "expected a table");
	json_object_object_foreach(table, key, value)
	{
		int action = -1;

		for (int j = 0; j < MG_ACT_COUNT; j++)
			if (!strcmp(key, actions[j].name)) {
				action = j;
				break;
			}
		if (action < 0)
			return failure(error, cap, key, "unknown action");
		if (!binding(&c->bindings[action], key, value, error, cap))
			return false;
	}
	return true;
}

/* The first key two actions share, if any. */
static bool shared_key(const mg_binding *a, const mg_binding *b)
{
	for (size_t i = 0; i < a->count; i++)
		for (size_t j = 0; j < b->count; j++)
			if (a->keys[i] == b->keys[j])
				return true;
	return false;
}

static bool validate_bindings(const mg_config *c, char *error, size_t cap)
{
	if (!c->bindings[MG_ACT_QUIT].count)
		return failure(error, cap, "quit", "must have a shortcut");
	for (int a = 0; a < MG_ACT_COUNT; a++)
		for (int b = a + 1; b < MG_ACT_COUNT; b++)
			if (shared_key(&c->bindings[a], &c->bindings[b])) {
				snprintf(error, cap,
					 "keybindings: conflict between %s "
					 "and %s",
					 actions[a].name, actions[b].name);
				return false;
			}
	return true;
}

typedef struct {
	const char *name;
	size_t offset;
} color_spec;

#define PALETTE_FIELD(name)                                                    \
	{#name, offsetof(mg_config, palette) + offsetof(ctui_palette, name)}

static const color_spec colors[] = {
    {"foreground", offsetof(mg_config, foreground)},
    {"background", offsetof(mg_config, background)},
    PALETTE_FIELD(bar),
    PALETTE_FIELD(dark),
    PALETTE_FIELD(soft),
    PALETTE_FIELD(inactive),
    PALETTE_FIELD(text),
    PALETTE_FIELD(green),
    PALETTE_FIELD(red),
    PALETTE_FIELD(yellow),
    PALETTE_FIELD(info),
    PALETTE_FIELD(green_bright),
    PALETTE_FIELD(yellow_bright),
    PALETTE_FIELD(red_bright),
    PALETTE_FIELD(accent),
    PALETTE_FIELD(cyan),
    PALETTE_FIELD(black),
};

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* "#RRGGBB" as the nearest xterm-256 index. */
static bool rgb_value(const char *s, int *out)
{
	unsigned rgb = 0;

	if (strlen(s) != 7 || s[0] != '#')
		return false;
	for (size_t i = 1; i < 7; i++) {
		int digit = hex_digit(s[i]);

		if (digit < 0)
			return false;
		rgb = (rgb << 4u) | (unsigned)digit;
	}
	*out = ctui_terminal_quantize_rgb(
	    (int)(rgb >> 16u), (int)((rgb >> 8u) & 255u), (int)(rgb & 255u));
	return true;
}

static bool color_value(struct json_object *value, int *out)
{
	static const char *const names[] = {"black",	    "red",
					    "green",	    "yellow",
					    "blue",	    "magenta",
					    "cyan",	    "white",
					    "bright_black", "bright_red",
					    "bright_green", "bright_yellow",
					    "bright_blue",  "bright_magenta",
					    "bright_cyan",  "bright_white"};
	const char *s;

	if (value && json_object_is_type(value, json_type_int)) {
		int64_t color = json_object_get_int64(value);

		if (color < -1 || color > 255)
			return false;
		*out = (int)color;
		return true;
	}
	if (!valid_string(value))
		return false;
	s = json_object_get_string(value);
	if (!strcasecmp(s, "default")) {
		*out = -1;
		return true;
	}
	for (size_t i = 0; i < COUNT(names); i++)
		if (!strcasecmp(s, names[i])) {
			*out = (int)i;
			return true;
		}
	return rgb_value(s, out);
}

static bool theme(mg_config *c, struct json_object *table, char *error,
		  size_t cap)
{
	if (!table)
		return true;
	if (!json_object_is_type(table, json_type_object))
		return failure(error, cap, "theme", "expected a table");
	json_object_object_foreach(table, key, value)
	{
		bool found = false;

		for (size_t j = 0; j < COUNT(colors); j++)
			if (!strcmp(key, colors[j].name)) {
				int *out =
				    (int *)((char *)c + colors[j].offset);

				if (!color_value(value, out))
					return failure(error, cap, key,
						       "expected -1..255, a "
						       "color name or #RRGGBB");
				found = true;
				break;
			}
		if (!found)
			return failure(error, cap, key, "unknown theme color");
	}
	return true;
}

/* The path of the file, left empty when there is no home to look in. */
static bool config_path(mg_config *c, char *error, size_t cap)
{
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");
	int n;

	if (xdg && xdg[0] == '/')
		n = snprintf(c->path, sizeof(c->path), "%s/" CONFIG_FILE, xdg);
	else if (home && home[0] == '/')
		n = snprintf(c->path, sizeof(c->path),
			     "%s/.config/" CONFIG_FILE, home);
	else
		return true;
	if (n < 0 || (size_t)n >= sizeof(c->path))
		return failure(error, cap, "config", "path is too long");
	return true;
}

/* The text of the file; NULL with the path emptied when there is none, NULL
 * with a message in error when it cannot be read. */
static char *read_file(mg_config *c, size_t *size, char *error, size_t cap)
{
	int fd = open(c->path, O_RDONLY | O_NONBLOCK);
	struct stat st;
	size_t used = 0;
	char *text;

	if (fd < 0) {
		if (errno == ENOENT)
			c->path[0] = '\0';
		else
			failure(error, cap, c->path, strerror(errno));
		return NULL;
	}
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
	    st.st_size > CONFIG_MAX) {
		close(fd);
		failure(error, cap, c->path,
			"expected a regular config file up to 64 KiB");
		return NULL;
	}
	*size = (size_t)st.st_size;
	text = malloc(*size + 1);
	if (!text) {
		close(fd);
		failure(error, cap, "config", "out of memory");
		return NULL;
	}
	while (used < *size) {
		ssize_t n = read(fd, text + used, *size - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		used += (size_t)n;
	}
	close(fd);
	text[used] = '\0';
	if (used != *size || memchr(text, 0, *size)) {
		free(text);
		failure(error, cap, c->path, "cannot read the whole TOML file");
		return NULL;
	}
	return text;
}

/* Fills c from the tables of root; false with a message in error. */
static bool read_tables(mg_config *c, struct json_object *root, char *error,
			size_t cap)
{
	json_object_object_foreach(root, key, value)
	{
		(void)value;
		if (strcmp(key, "keybindings") != 0 &&
		    strcmp(key, "theme") != 0)
			return failure(error, cap, key,
				       "unknown configuration table");
	}
	return bindings(c, field(root, "keybindings"), error, cap) &&
	       theme(c, field(root, "theme"), error, cap) &&
	       validate_bindings(c, error, cap);
}

bool mg_config_load(mg_config *c, char *error, size_t cap)
{
	char detail[256] = "";
	struct json_object *root;
	mg_config candidate;
	size_t size = 0;
	char *text;
	bool ok;

	mg_config_default(c);
	if (!config_path(c, error, cap))
		return false;
	if (!c->path[0])
		return true;
	error[0] = '\0';
	text = read_file(c, &size, error, cap);
	if (!text)
		return !error[0];
	root = mg_toml_parse(text, size, c->path, detail, sizeof(detail));
	free(text);
	if (!root)
		return failure(error, cap, c->path, detail);
	candidate = *c;
	ok = read_tables(&candidate, root, detail, sizeof(detail));
	json_object_put(root);
	if (!ok)
		return failure(error, cap, c->path, detail);
	*c = candidate;
	return true;
}

void mg_config_apply(mg_config *c)
{
	static const struct {
		ctui_pair pair;
		size_t color; /* offset of its foreground in the palette */
	} pairs[] = {
	    {CTUI_PAIR_MUTED, offsetof(ctui_palette, inactive)},
	    {CTUI_PAIR_BORDER, offsetof(ctui_palette, soft)},
	    {CTUI_PAIR_BORDER_SELECTED, offsetof(ctui_palette, accent)},
	    {CTUI_PAIR_ERROR, offsetof(ctui_palette, red)},
	    {CTUI_PAIR_CURSOR, offsetof(ctui_palette, cyan)},
	    {CTUI_PAIR_GAUGE_GREEN, offsetof(ctui_palette, green)},
	    {CTUI_PAIR_GAUGE_GREEN_BRIGHT,
	     offsetof(ctui_palette, green_bright)},
	    {CTUI_PAIR_GAUGE_YELLOW, offsetof(ctui_palette, yellow)},
	    {CTUI_PAIR_GAUGE_YELLOW_BRIGHT,
	     offsetof(ctui_palette, yellow_bright)},
	    {CTUI_PAIR_GAUGE_RED, offsetof(ctui_palette, red)},
	    {CTUI_PAIR_GAUGE_RED_BRIGHT, offsetof(ctui_palette, red_bright)},
	    {CTUI_PAIR_GAUGE_EMPTY, offsetof(ctui_palette, soft)},
	};

	ctui_theme_set_palette(&c->palette);
	ctui_theme_init();
	c->style.attr[CTUI_PAIR_BODY] =
	    ctui_attr_color(c->foreground, c->background);
	c->style.attr[CTUI_PAIR_HEADING] =
	    ctui_attr_color(c->foreground, c->background);
	/* the pairs drawn on the background keep their colour on it */
	for (size_t i = 0; i < COUNT(pairs); i++)
		c->style.attr[pairs[i].pair] = ctui_attr_color(
		    *(const int *)((const char *)&c->palette + pairs[i].color),
		    c->background);
	bkgd((chtype)' ' | (chtype)c->style.attr[CTUI_PAIR_BODY]);
}

void mg_config_dump(FILE *out)
{
	mg_config c;

	mg_config_default(&c);
	fputs("# mixer-gpd configuration; unspecified values retain their "
	      "defaults.\n[keybindings]\n",
	      out);
	for (size_t i = 0; i < MG_ACT_COUNT; i++) {
		fprintf(out, "%s = [", actions[i].name);
		for (size_t j = 0;
		     j < MG_BINDING_KEYS && actions[i].defaults[j]; j++)
			fprintf(out, "%s\"%s\"", j ? ", " : "",
				actions[i].defaults[j]);
		fputs("]\n", out);
	}
	fputs("\n# xterm-256 indexes (-1 = terminal default), names or #RRGGBB "
	      "strings\n[theme]\n",
	      out);
	for (size_t i = 0; i < COUNT(colors); i++)
		fprintf(out, "%s = %d\n", colors[i].name,
			*(const int *)((const char *)&c + colors[i].offset));
}
