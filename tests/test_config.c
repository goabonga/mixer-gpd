/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* The configuration file: where it is read, its keys, its theme and its
 * errors. */

#include "check.h"

#include "mixer_gpd/config.h"

#include <ncurses.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char home[] = "/tmp/mixer-gpd-config-XXXXXX";
static char folder[256];
static char path[320];

/* Loads a configuration file holding text. */
static bool load(const char *text, mg_config *c, char *error, size_t cap)
{
	FILE *f = fopen(path, "w");

	mg_config_default(c);
	if (!f)
		return false;
	fputs(text, f);
	fclose(f);
	return mg_config_load(c, error, cap);
}

static void test_key_names(void)
{
	CHECK(mg_config_key("Ctrl+L") == 12);
	CHECK(mg_config_key("ctrl+l") == 12);
	CHECK(mg_config_key("F1") == KEY_F(1));
	CHECK(mg_config_key("F24") == KEY_F(24));
	CHECK(mg_config_key("PageDown") == KEY_NPAGE);
	CHECK(mg_config_key("Enter") == '\n');
	CHECK(mg_config_key("Space") == ' ');
	CHECK(mg_config_key("tab") == '\t');
	CHECK(mg_config_key("+") == '+');
	CHECK(mg_config_key("F25") == -1);
	CHECK(mg_config_key("F") == 'F');
	CHECK(mg_config_key("Ctrl+1") == -1);
	CHECK(mg_config_key("Hyper+X") == -1);
	CHECK(mg_config_key(" ") == -1);
	CHECK(mg_config_key("") == -1);
}

static void test_default_keys(void)
{
	static const struct {
		int key;
		mg_action action;
	} keys[] = {
	    {KEY_F(1), MG_ACT_HELP},   {'?', MG_ACT_HELP},
	    {'q', MG_ACT_QUIT},	       {'1', MG_ACT_OUTPUT_PAGE},
	    {'2', MG_ACT_INPUT_PAGE},  {'\t', MG_ACT_SWITCH_PAGE},
	    {KEY_UP, MG_ACT_UP},       {KEY_DOWN, MG_ACT_DOWN},
	    {'+', MG_ACT_VOLUME_UP},   {KEY_RIGHT, MG_ACT_VOLUME_UP},
	    {'-', MG_ACT_VOLUME_DOWN}, {KEY_LEFT, MG_ACT_VOLUME_DOWN},
	    {'m', MG_ACT_MUTE},	       {'o', MG_ACT_DEVICE},
	    {' ', MG_ACT_CHECKBOX},    {12, MG_ACT_REDRAW},
	    {'x', MG_ACT_COUNT},       {ERR, MG_ACT_COUNT},
	};
	mg_config c;

	mg_config_default(&c);
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		CHECK(mg_config_action(&c, keys[i].key) == keys[i].action);
	/* every action has a key */
	for (size_t a = 0; a < MG_ACT_COUNT; a++)
		CHECK(c.bindings[a].count > 0);
	CHECK(strcmp(c.bindings[MG_ACT_HELP].label, "F1 / ?") == 0);
	CHECK(strcmp(c.bindings[MG_ACT_VOLUME_UP].label, "+ / Right") == 0);
	CHECK(strcmp(c.bindings[MG_ACT_REDRAW].label, "Ctrl+L") == 0);
}

static void test_keybindings(void)
{
	mg_config c;
	char error[256] = "";

	CHECK(load("[keybindings]\nquit = \"x\"\nmute = []\n"
		   "volume_up = [\"u\", \"PageUp\", \"Enter\"]\n",
		   &c, error, sizeof(error)));
	CHECK(mg_config_action(&c, 'x') == MG_ACT_QUIT);
	CHECK(mg_config_action(&c, 'q') == MG_ACT_COUNT);
	CHECK(mg_config_action(&c, 'm') == MG_ACT_COUNT);
	CHECK(strcmp(c.bindings[MG_ACT_MUTE].label, "Disabled") == 0);
	CHECK(mg_config_action(&c, 'u') == MG_ACT_VOLUME_UP);
	CHECK(mg_config_action(&c, KEY_PPAGE) == MG_ACT_VOLUME_UP);
	/* the codes curses gives for Enter are one key */
	CHECK(mg_config_action(&c, '\r') == MG_ACT_VOLUME_UP);
	CHECK(mg_config_action(&c, KEY_ENTER) == MG_ACT_VOLUME_UP);
	CHECK(mg_config_action(&c, '+') == MG_ACT_COUNT);
	CHECK(strcmp(c.bindings[MG_ACT_VOLUME_UP].label,
		     "u / PageUp / Enter") == 0);
	/* what is left out keeps its default */
	CHECK(mg_config_action(&c, 'o') == MG_ACT_DEVICE);
}

static void test_defaults(void)
{
	mg_config c;
	ctui_palette palette = ctui_palette_default();

	mg_config_default(&c);
	CHECK(c.foreground == -1 && c.background == -1);
	CHECK(memcmp(&c.palette, &palette, sizeof(palette)) == 0);
	CHECK(c.path[0] == '\0');
}

static void test_missing_file(void)
{
	mg_config c;
	char error[256] = "";

	unlink(path);
	CHECK(mg_config_load(&c, error, sizeof(error)));
	CHECK(c.path[0] == '\0');
	CHECK(c.background == -1);
}

static void test_home(void)
{
	mg_config c;
	char error[256] = "";
	char parent[300];
	char moved[320];
	char expected[340];

	/* without XDG_CONFIG_HOME the file is under ~/.config */
	unsetenv("XDG_CONFIG_HOME");
	setenv("HOME", home, 1);
	CHECK(mg_config_load(&c, error, sizeof(error)));
	CHECK(c.path[0] == '\0');
	snprintf(parent, sizeof(parent), "%s/.config", home);
	snprintf(moved, sizeof(moved), "%s/mixer-gpd", parent);
	snprintf(expected, sizeof(expected), "%s/config.toml", moved);
	CHECK(mkdir(parent, 0700) == 0);
	CHECK(rename(folder, moved) == 0);
	CHECK(mg_config_load(&c, error, sizeof(error)));
	CHECK(strcmp(c.path, expected) == 0);
	CHECK(c.palette.bar == 17);
	/* a relative directory is not looked in */
	setenv("HOME", "somewhere", 1);
	CHECK(mg_config_load(&c, error, sizeof(error)));
	CHECK(c.path[0] == '\0');
	unlink(expected);
	rmdir(moved);
	rmdir(parent);
}

static void test_theme(void)
{
	mg_config c;
	char error[256] = "";

	CHECK(load("[theme]\nbar = 17\naccent = \"#ff0000\"\n"
		   "background = \"bright_blue\"\nforeground = \"default\"\n",
		   &c, error, sizeof(error)));
	CHECK(strcmp(c.path, path) == 0);
	CHECK(c.palette.bar == 17);
	CHECK(c.palette.accent == 196);
	CHECK(c.background == 12);
	CHECK(c.foreground == -1);
	/* what is left out keeps its default */
	CHECK(c.palette.green == ctui_palette_default().green);
}

static void test_errors(void)
{
	static const struct {
		const char *text;
		const char *message;
	} cases[] = {
	    {"[keybindings]\nfly = \"f\"\n", "fly: unknown action"},
	    {"[keybindings]\nquit = []\n", "quit: must have a shortcut"},
	    {"[keybindings]\nquit = \"Hyper+X\"\n", "quit: invalid shortcut"},
	    {"[keybindings]\nquit = \"?\"\n",
	     "keybindings: conflict between help and quit"},
	    {"[keybindings]\nmute = \"q\"\n",
	     "keybindings: conflict between quit and mute"},
	    {"[keybindings]\nup = \"k\"\ndown = [\"j\", \"k\"]\n",
	     "keybindings: conflict between up and down"},
	    {"[keybindings]\nmute = 1\n",
	     "mute: expected a shortcut string or array"},
	    {"[keybindings]\nmute = [\"a\", \"b\", \"c\", \"d\", \"e\"]\n",
	     "mute: expected up to four distinct shortcut strings"},
	    {"[keybindings]\nmute = [\"a\", \"a\"]\n",
	     "mute: expected up to four distinct shortcut strings"},
	    {"[keybindings]\nmute = [\"a\", 1]\n",
	     "mute: expected up to four distinct shortcut strings"},
	    {"keybindings = 1\n", "keybindings: expected a table"},
	    {"[theme]\nbar = 256\n", "bar: expected -1..255"},
	    {"[theme]\nbar = -2\n", "bar: expected -1..255"},
	    {"[theme]\nbar = \"#12345\"\n", "bar: expected -1..255"},
	    {"[theme]\nbar = \"#12345g\"\n", "bar: expected -1..255"},
	    {"[theme]\nbar = \"pink\"\n", "bar: expected -1..255"},
	    {"[theme]\nbar = 1.5\n", "bar: expected -1..255"},
	    {"[theme]\nglow = 1\n", "glow: unknown theme color"},
	    {"theme = 1\n", "theme: expected a table"},
	    {"[colours]\n", "colours: unknown configuration table"},
	    {"[theme\n", path},
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		mg_config c;
		char error[512] = "";
		bool ok = load(cases[i].text, &c, error, sizeof(error));

		CHECK(!ok);
		CHECK(strstr(error, cases[i].message) != NULL);
		/* a refused file leaves the defaults */
		CHECK(c.palette.bar == ctui_palette_default().bar);
		CHECK(mg_config_action(&c, 'q') == MG_ACT_QUIT);
		CHECK(mg_config_action(&c, 'm') == MG_ACT_MUTE);
		if (ok || !strstr(error, cases[i].message))
			fprintf(stderr, "  case %zu: %s\n", i, error);
	}
}

static void test_dump_is_valid(void)
{
	mg_config c;
	mg_config defaults;
	char error[512] = "";
	FILE *f = fopen(path, "w");

	CHECK(f != NULL);
	if (!f)
		return;
	mg_config_dump(f);
	fclose(f);
	CHECK(mg_config_load(&c, error, sizeof(error)));
	CHECK(strcmp(c.path, path) == 0);
	mg_config_default(&defaults);
	CHECK(memcmp(c.bindings, defaults.bindings, sizeof(c.bindings)) == 0);
	CHECK(memcmp(&c.palette, &defaults.palette, sizeof(c.palette)) == 0);
	CHECK(c.foreground == defaults.foreground);
	CHECK(c.background == defaults.background);
}

static void test_unreadable(void)
{
	mg_config c;
	char error[512] = "";

	/* a directory in place of the file */
	unlink(path);
	CHECK(mkdir(path, 0700) == 0);
	CHECK(!mg_config_load(&c, error, sizeof(error)));
	CHECK(strstr(error, "expected a regular config file") != NULL);
	rmdir(path);
}

int main(void)
{
	char error[256];
	mg_config c;

	if (!mkdtemp(home))
		return 1;
	snprintf(folder, sizeof(folder), "%s/mixer-gpd", home);
	snprintf(path, sizeof(path), "%s/config.toml", folder);
	mkdir(folder, 0700);
	setenv("XDG_CONFIG_HOME", home, 1);
	test_key_names();
	test_default_keys();
	test_defaults();
	test_missing_file();
	test_keybindings();
	test_theme();
	test_errors();
	test_dump_is_valid();
	test_unreadable();
	CHECK(load("[theme]\nbar = 17\n", &c, error, sizeof(error)));
	test_home();
	rmdir(home);
	return check_finish(
	    "config: location, keys, theme, colours, dump and refused files");
}
