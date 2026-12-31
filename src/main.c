/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/* mixer: audio mixer of the GPD Pocket. */

#include "mixer_gpd/config.h"
#include "mixer_gpd/meter.h"
#include "mixer_gpd/mixer.h"
#include "mixer_gpd/state.h"
#include "mixer_gpd/ui.h"
#include "mixer_gpd/version.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CARD_DEFAULT "hw:chtrt5645"

static void usage(FILE *f)
{
	fputs("mixer [--card hw:chtrt5645] [--demo] [--list]\n"
	      "--input-device PCM selects the capture PCM of the IN meter.\n"
	      "--output-monitor PCM selects an ALSA capture PCM monitoring "
	      "the output.\n"
	      "--audio-info prints the resolved sources without opening "
	      "hardware.\n"
	      "--no-meters disables signal capture. --demo runs without a "
	      "sound card. --list prints the controls.\n"
	      "--store FILE saves every writable control of the card; "
	      "--restore FILE puts them back (nothing if FILE is missing).\n"
	      "--set NAME ACTION changes one control: toggle, mute, unmute, "
	      "N%, N%+ or N%-, then prints what --get prints.\n"
	      "--get NAME prints the volume percent and on|off of one "
	      "control, a dash when it has none.\n"
	      "--get-output prints where mixer-daemon plays; --set-output "
	      "auto|card|DEVICE chooses it (a Bluetooth device by name or "
	      "address).\n"
	      "--app NAME with --get-output or --set-output is for one "
	      "application of --list: default|card|DEVICE, default being "
	      "where the others play.\n"
	      "--get-input prints the microphone it records; --set-input "
	      "card|DEVICE chooses it.\n"
	      "--dump-config prints the default configuration file of the "
	      "interface; --check-config validates the one in place.\n"
	      "Default keys: 1 output; 2 input; Tab switches; up/down select; "
	      "+/- volume; "
	      "m mute; o output or input; F1 or ? the shortcuts; q quit.\n",
	      f);
}

/*
 * Index of the control called name, copied to out; -1 after saying why. The
 * name "Bluetooth" alone is the first Bluetooth device. The daemon is only
 * asked for its applications when nothing else has that name.
 */
static long find_control(mg_mixer *m, const char *name, mg_control *out)
{
	static const char prefix[] = "Bluetooth ";
	bool alias = !strcmp(name, "Bluetooth");
	long first = -1;
	size_t known = mg_count(m);

	for (size_t i = 0; i < mg_count(m); i++) {
		int r = mg_read(m, i, out);

		if (r < 0) {
			fprintf(stderr, "Cannot read mixer: %s\n", mg_error(r));
			return -1;
		}
		if (!strcmp(out->name, name))
			return (long)i;
		if (alias && first < 0 &&
		    !strncmp(out->name, prefix, sizeof(prefix) - 1))
			first = (long)i;
		if (i + 1 == known && first < 0)
			mg_refresh(m);
	}
	if (first >= 0 && mg_read(m, (size_t)first, out) == 0)
		return first;
	fprintf(stderr, "No control named %s\n", name);
	return -1;
}

static void print_control(const mg_control *c)
{
	if (c->volume_available)
		printf("%d", c->percent);
	else
		putchar('-');
	printf(" %s\n", c->switch_available ? (c->muted ? "off" : "on") : "-");
}

typedef enum { ACT_TOGGLE, ACT_MUTE, ACT_UNMUTE, ACT_STEP, ACT_LEVEL } act_kind;

typedef struct {
	act_kind kind;
	int value;
} set_action;

/* toggle, mute, unmute, N% (that level), N%+ and N%- (a step): amixer's words.
 */
static bool parse_action(const char *text, set_action *a)
{
	char *end;
	long n;

	if (!strcmp(text, "toggle")) {
		*a = (set_action){ACT_TOGGLE, 0};
		return true;
	}
	if (!strcmp(text, "mute")) {
		*a = (set_action){ACT_MUTE, 0};
		return true;
	}
	if (!strcmp(text, "unmute")) {
		*a = (set_action){ACT_UNMUTE, 0};
		return true;
	}
	n = strtol(text, &end, 10);
	if (end == text || n < 0 || n > 100 || *end != '%')
		return false;
	if (!end[1]) {
		*a = (set_action){ACT_LEVEL, (int)n};
		return true;
	}
	if (end[2] || (end[1] != '+' && end[1] != '-'))
		return false;
	*a = (set_action){ACT_STEP, end[1] == '+' ? (int)n : -(int)n};
	return true;
}

static int apply_action(mg_mixer *m, size_t index, const mg_control *c,
			const set_action *a)
{
	if (a->kind <= ACT_UNMUTE && !c->switch_available)
		return -ENOTSUP;
	switch (a->kind) {
	case ACT_TOGGLE:
		return mg_change(m, index, 0, true);
	case ACT_MUTE:
		return c->muted ? 0 : mg_change(m, index, 0, true);
	case ACT_UNMUTE:
		return c->muted ? mg_change(m, index, 0, true) : 0;
	case ACT_STEP:
		return mg_change(m, index, a->value, false);
	case ACT_LEVEL:
		return mg_change(m, index, a->value - c->percent, false);
	}
	return -EINVAL;
}

typedef struct {
	const char *card;
	const char *get;
	const char *set;
	const char *action;
	const char *set_output;
	const char *app;
	const char *set_input;
	bool get_output;
	bool get_input;
	const char *store;
	const char *restore;
	bool demo;
	bool list;
	bool audio_info;
	bool dump_config;
	bool check_config;
	mg_meter_config meter;
} options;

/* Returns 0, or the exit status to stop with (-1: print nothing more). */
static int parse_options(int argc, char **argv, options *o)
{
	static const struct option opts[] = {
	    {"help", no_argument, NULL, 'h'},
	    {"version", no_argument, NULL, 'V'},
	    {"card", required_argument, NULL, 'c'},
	    {"input-device", required_argument, NULL, 'i'},
	    {"output-monitor", required_argument, NULL, 'o'},
	    {"no-meters", no_argument, NULL, 'n'},
	    {"demo", no_argument, NULL, 'd'},
	    {"list", no_argument, NULL, 'l'},
	    {"get", required_argument, NULL, 'g'},
	    {"set", required_argument, NULL, 's'},
	    {"get-output", no_argument, NULL, 'G'},
	    {"set-output", required_argument, NULL, 'S'},
	    {"app", required_argument, NULL, 'A'},
	    {"get-input", no_argument, NULL, 'I'},
	    {"set-input", required_argument, NULL, 'N'},
	    {"store", required_argument, NULL, 't'},
	    {"restore", required_argument, NULL, 'r'},
	    {"audio-info", no_argument, NULL, 'a'},
	    {"dump-config", no_argument, NULL, 'D'},
	    {"check-config", no_argument, NULL, 'C'},
	    {NULL, 0, NULL, 0},
	};
	int c;

	while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
		switch (c) {
		case 'h':
			usage(stdout);
			return -1;
		case 'V':
			puts("mixer " MIXER_VERSION);
			return -1;
		case 'c':
			o->card = optarg;
			break;
		case 'i':
			o->meter.input_device = optarg;
			break;
		case 'o':
			o->meter.output_device = optarg;
			break;
		case 'n':
			o->meter.disabled = true;
			break;
		case 'd':
			o->demo = true;
			break;
		case 'l':
			o->list = true;
			break;
		case 'g':
			o->get = optarg;
			break;
		case 's':
			o->set = optarg;
			/* --set takes the action as its second word */
			if (optind >= argc) {
				fputs("--set needs a control and an action\n",
				      stderr);
				return 2;
			}
			o->action = argv[optind++];
			break;
		case 'G':
			o->get_output = true;
			break;
		case 'S':
			o->set_output = optarg;
			break;
		case 'A':
			o->app = optarg;
			break;
		case 'I':
			o->get_input = true;
			break;
		case 'N':
			o->set_input = optarg;
			break;
		case 't':
			o->store = optarg;
			break;
		case 'r':
			o->restore = optarg;
			break;
		case 'a':
			o->audio_info = true;
			break;
		case 'D':
			o->dump_config = true;
			break;
		case 'C':
			o->check_config = true;
			break;
		default:
			fputs("Invalid arguments; use --help\n", stderr);
			return 2;
		}
	}
	if (o->app && !o->get_output && !o->set_output) {
		fputs("--app needs --get-output or --set-output\n", stderr);
		return 2;
	}
	if (optind < argc) {
		fputs("Invalid arguments; use --help\n", stderr);
		return 2;
	}
	return 0;
}

static int run_store(const options *o)
{
	int n = mg_state_store(o->card, o->store);

	if (n < 0) {
		fprintf(stderr, "Cannot store %s in %s: %s\n", o->card,
			o->store, mg_error(n));
		return 1;
	}
	printf("Stored %d controls of %s in %s\n", n, o->card, o->store);
	return 0;
}

static int run_restore(const options *o)
{
	unsigned int skipped;
	int n = mg_state_restore(o->card, o->restore, &skipped);

	if (n == -ENOENT && access(o->restore, F_OK)) {
		printf("No saved state in %s: %s left as it is\n", o->restore,
		       o->card);
		return 0;
	}
	if (n < 0) {
		fprintf(stderr, "Cannot restore %s from %s: %s\n", o->card,
			o->restore, mg_error(n));
		return 1;
	}
	printf("Restored %d controls of %s from %s (%u skipped)\n", n, o->card,
	       o->restore, skipped);
	return 0;
}

static int run_list(mg_mixer *m)
{
	mg_refresh(m); /* the applications of the daemon */
	for (size_t i = 0; i < mg_count(m); i++) {
		mg_control c;
		int rc = mg_read(m, i, &c);

		if (rc < 0) {
			fprintf(stderr, "Cannot read mixer: %s\n",
				mg_error(rc));
			return 1;
		}
		printf("%s %s: volume=%s mute=%s\n",
		       c.direction == MG_INPUT ? "input"
		       : c.direction == MG_APP ? "app"
					       : "output",
		       c.name, c.volume_available ? "yes" : "no",
		       c.switch_available ? "yes" : "no");
	}
	return 0;
}

static int run_set(mg_mixer *m, const options *o, const set_action *a)
{
	mg_control c;
	long i = find_control(m, o->set, &c);
	int r;

	if (i < 0)
		return 1;
	r = apply_action(m, (size_t)i, &c, a);
	if (r < 0) {
		fprintf(stderr, "Cannot change %s: %s\n", o->set, mg_error(r));
		return 1;
	}
	r = mg_read(m, (size_t)i, &c);
	if (r < 0) {
		fprintf(stderr, "Cannot read mixer: %s\n", mg_error(r));
		return 1;
	}
	print_control(&c);
	return 0;
}

/* Chooses (when what is given) and prints where the daemon plays. */
static int run_output(mg_mixer *m, const char *what)
{
	char label[MG_OUTPUT_LABEL_MAX];
	int rc = mg_refresh(m);

	if (rc >= 0 && what)
		rc = mg_output_set(m, what);
	if (rc >= 0)
		rc = mg_output_label(m, label, sizeof(label));
	if (rc < 0) {
		fprintf(stderr, "Cannot %s the output: %s\n",
			what ? "choose" : "read", mg_error(rc));
		return 1;
	}
	puts(label);
	return 0;
}

/* The same for one application. */
static int run_app_output(mg_mixer *m, const char *app, const char *what)
{
	char label[MG_OUTPUT_LABEL_MAX];
	mg_control c;
	long i;
	int rc = mg_refresh(m);

	if (rc >= 0) {
		i = find_control(m, app, &c);
		if (i < 0)
			return 1;
		if (what)
			rc = mg_app_output_set(m, (size_t)i, what);
		if (rc >= 0)
			rc = mg_app_output_label(m, (size_t)i, label,
						 sizeof(label));
	}
	if (rc < 0) {
		fprintf(stderr, "Cannot %s the output of %s: %s\n",
			what ? "choose" : "read", app, mg_error(rc));
		return 1;
	}
	puts(label);
	return 0;
}

/* Chooses (when what is given) and prints the microphone the daemon records. */
static int run_input(mg_mixer *m, const char *what)
{
	char label[MG_OUTPUT_LABEL_MAX];
	int rc = mg_refresh(m);

	if (rc >= 0 && what)
		rc = mg_input_set(m, what);
	if (rc >= 0)
		rc = mg_input_label(m, label, sizeof(label));
	if (rc < 0) {
		fprintf(stderr, "Cannot %s the microphone: %s\n",
			what ? "choose" : "read", mg_error(rc));
		return 1;
	}
	puts(label);
	return 0;
}

/* The PCM of the IN meter when none is given: the mixer_input route of the
 * installed ALSA configuration, else plughw: of the card. */
static void choose_input(options *o, char *buffer, size_t size)
{
	snd_config_t *node = NULL;

	if (!o->demo && !o->meter.input_device &&
	    !strcmp(o->card, CARD_DEFAULT) && snd_config_update() >= 0 &&
	    !snd_config_search(snd_config, "pcm.mixer_input", &node))
		o->meter.input_device = "mixer_input";
	if (!o->meter.input_device && !strncmp(o->card, "hw:", 3)) {
		snprintf(buffer, size, "plughw:%s", o->card + 3);
		o->meter.input_device = buffer;
	}
}

/* Says whether the configuration file in place is valid, and which it is. */
static int run_check_config(void)
{
	static mg_config config;
	char error[512];

	if (!mg_config_load(&config, error, sizeof(error))) {
		fprintf(stderr, "Invalid configuration: %s\n", error);
		return 1;
	}
	printf("Configuration valid: %s\n",
	       config.path[0] ? config.path : "defaults");
	return 0;
}

/* The interface, with the keys and the colours of the configuration file. */
static int run_interface(mg_mixer *m, const options *o)
{
	static mg_config config;
	char error[512];

	if (!mg_config_load(&config, error, sizeof(error))) {
		fprintf(stderr, "Invalid configuration: %s\n", error);
		return 1;
	}
	return mg_ui(m, o->card, o->demo, &o->meter, &config);
}

static int run(options *o, const set_action *a)
{
	mg_mixer *m;
	int rc;

	o->meter.demo = o->demo;
	rc = mg_open(&m, o->card, o->demo);
	if (rc < 0) {
		fprintf(stderr, "Cannot open %s: %s\n", o->card, mg_error(rc));
		return 1;
	}
	if (o->list) {
		rc = run_list(m);
	} else if (o->get) {
		mg_control c;
		long i = find_control(m, o->get, &c);

		if (i >= 0)
			print_control(&c);
		rc = i >= 0 ? 0 : 1;
	} else if (o->app) {
		rc = run_app_output(m, o->app, o->set_output);
	} else if (o->get_output || o->set_output) {
		rc = run_output(m, o->set_output);
	} else if (o->get_input || o->set_input) {
		rc = run_input(m, o->set_input);
	} else if (o->set) {
		rc = run_set(m, o, a);
	} else if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
		fputs("A terminal is required; use --list, --get or --set\n",
		      stderr);
		rc = 1;
	} else {
		rc = run_interface(m, o);
	}
	mg_close(m);
	return rc;
}

int main(int argc, char **argv)
{
	options o = {.card = CARD_DEFAULT};
	set_action action = {0};
	char input_device[256];
	int rc = parse_options(argc, argv, &o);

	if (rc < 0)
		return 0;
	if (rc)
		return rc;
	if (o.set && !parse_action(o.action, &action)) {
		fprintf(
		    stderr,
		    "Invalid action %s; use toggle, mute, unmute, N%%, N%%+ "
		    "or N%%-\n",
		    o.action);
		return 2;
	}
	if (o.dump_config) {
		mg_config_dump(stdout);
		return 0;
	}
	if (o.check_config)
		return run_check_config();
	if (o.store && o.restore) {
		fputs("Choose --store or --restore\n", stderr);
		return 2;
	}
	if (o.store)
		return run_store(&o);
	if (o.restore)
		return run_restore(&o);
	choose_input(&o, input_device, sizeof(input_device));
	if (o.audio_info) {
		printf(
		    "Card: %s\nInput PCM: %s\nOutput monitor: %s\nMeters: %s\n",
		    o.card,
		    o.meter.input_device ? o.meter.input_device : "default",
		    o.meter.output_device ? o.meter.output_device
					  : "mixer-daemon",
		    o.meter.disabled ? "disabled" : "enabled");
		return 0;
	}
	return run(&o, &action);
}
