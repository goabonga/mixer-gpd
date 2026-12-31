# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>

CC      ?= cc
ifeq ($(origin CXX),default)
CXX := $(if $(findstring clang,$(CC)),clang++,g++)
endif
CFLAGS  ?= -O2
WERROR  ?= -Werror
CFLAGS  += -std=c17 -Wall -Wextra -Wpedantic $(WERROR) -Iinclude
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++11 -Wall -Wextra -Wpedantic $(WERROR) -Iinclude
# The C++ runtime of the toml11 bridge, for the tests linked by $(CC).
CXXLIBS ?= -lstdc++
CPPFLAGS += -D_GNU_SOURCE
PREFIX  ?= /usr/local
SYSCONFDIR ?= /etc
PKG_CONFIG ?= pkg-config
PYTHON ?= python3
SANITIZE ?= address,undefined
# -fno-pie -no-pie: on linux-hardened a PIE lands inside the ASan shadow range.
SAN_FLAGS := -g -fno-pie -no-pie $(if $(SANITIZE),-fsanitize=$(SANITIZE) -fno-sanitize-recover=all)
SOURCES := $(wildcard src/*.c src/*.cpp include/mixer_gpd/*.h tests/*.c)
HEADERS := $(wildcard include/mixer_gpd/*.h)
BUILD   := build
PLUGIN  := libasound_module_pcm_mixer.so
STUB    := libasound_module_pcm_stub.so
STUB_CTL := libasound_module_ctl_stub.so

.PHONY: all help test format format-check lint clean install uninstall

all: $(BUILD)/mixer $(BUILD)/mixer-daemon $(BUILD)/$(PLUGIN) ## Build everything (default target).

# ctui provides the interface components. CTUI_DIR=path (command line or
# environment) selects that checkout, built on demand, to develop against a
# local ctui; otherwise an installed ctui.pc is used, else the sibling
# checkout ../ctui.
CTUI_DIR ?= ../ctui
ifneq ($(origin CTUI_DIR),file)
CTUI_LOCAL := yes
else ifneq ($(shell $(PKG_CONFIG) --exists ctui && echo yes),yes)
CTUI_LOCAL := yes
endif
ifdef CTUI_LOCAL
CTUI_CFLAGS := -I$(CTUI_DIR)/include
CTUI_LIBS := $(CTUI_DIR)/build/libctui.a -lm
CTUI_DEP := $(CTUI_DIR)/build/libctui.a
else
CTUI_CFLAGS := $(shell $(PKG_CONFIG) --cflags ctui)
CTUI_LIBS := $(shell $(PKG_CONFIG) --libs ctui)
CTUI_DEP :=
endif
NCURSES_CFLAGS := $(shell $(PKG_CONFIG) --cflags ncursesw)
NCURSES_LIBS := $(shell $(PKG_CONFIG) --libs ncursesw)

$(CTUI_DIR)/build/libctui.a:
	$(MAKE) -C $(CTUI_DIR) build/libctui.a

ALSA_CFLAGS := $(shell $(PKG_CONFIG) --cflags alsa)
ALSA_LIBS := $(shell $(PKG_CONFIG) --libs alsa)

# The configuration file of the interface is read by toml11, a C++ library,
# behind a bridge that hands it to the C code as a json-c tree.
JSON_CFLAGS := $(shell $(PKG_CONFIG) --cflags json-c)
JSON_LIBS := $(shell $(PKG_CONFIG) --libs json-c)

MIXER_OBJECT_SOURCES := src/main.c src/ui.c src/config.c src/help.c src/mixer.c src/route_switch.c src/client.c src/proto.c src/state.c src/meter.c src/bluetooth.c

MIXER_OBJECTS := $(MIXER_OBJECT_SOURCES:src/%.c=$(BUILD)/%.o) $(BUILD)/toml_bridge.o

$(BUILD)/mixer: $(MIXER_OBJECTS) $(CTUI_DEP)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ \
		$(MIXER_OBJECTS) $(CTUI_LIBS) $(NCURSES_LIBS) $(ALSA_LIBS) $(JSON_LIBS) -lm -pthread

$(BUILD)/toml_bridge.o: src/toml_bridge.cpp include/mixer_gpd/toml_bridge.h | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(JSON_CFLAGS) -c -o $@ $<

$(BUILD)/%.o: src/%.c $(HEADERS) $(CTUI_DEP) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(CTUI_CFLAGS) $(NCURSES_CFLAGS) $(JSON_CFLAGS) -pthread -c -o $@ $<

PLUGIN_SOURCES := src/plugin.c src/proto.c src/ring.c
ALSA_PLUGIN_DIR ?= $(PREFIX)/lib/alsa-lib

DAEMON_SOURCES := src/daemon.c src/microphone.c src/outputs.c src/pcm.c src/server.c src/proto.c src/ring.c src/engine.c src/bluetooth.c

$(BUILD)/mixer-daemon: $(DAEMON_SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(LDFLAGS) -o $@ \
		$(DAEMON_SOURCES) $(ALSA_LIBS) -lm -pthread

$(BUILD)/$(PLUGIN): $(PLUGIN_SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(LDFLAGS) -fPIC -DPIC -shared \
		-o $@ $(PLUGIN_SOURCES) $(ALSA_LIBS) -pthread

$(BUILD):
	mkdir -p $@

# Unit tests, built with the address and undefined behaviour sanitizers.
test: $(BUILD)/test_ring $(BUILD)/test_engine $(BUILD)/test_proto $(BUILD)/test_server $(BUILD)/test_daemon $(BUILD)/mixer-daemon $(BUILD)/test-mixer-daemon $(BUILD)/$(STUB) $(BUILD)/$(STUB_CTL) $(BUILD)/test_plugin $(BUILD)/$(PLUGIN) $(BUILD)/test_client $(BUILD)/test_route_switch $(BUILD)/test_mixer $(BUILD)/test_state $(BUILD)/test_meter $(BUILD)/mixer $(BUILD)/test_routing $(BUILD)/test_bluetooth $(BUILD)/test_config $(BUILD)/test_help ## Build and run the unit tests.
	$(BUILD)/test_ring
	$(BUILD)/test_engine
	$(BUILD)/test_proto
	$(BUILD)/test_server
	MIXER_DAEMON_BIN=$(BUILD)/test-mixer-daemon $(BUILD)/test_daemon
	MIXER_BIN=$(BUILD)/mixer MIXER_DAEMON_BIN=$(BUILD)/test-mixer-daemon STUB_PCM=$(BUILD)/$(STUB) STUB_CTL=$(BUILD)/$(STUB_CTL) $(PYTHON) -I tests/test_streams.py
	TSAN_OPTIONS=suppressions=tests/tsan.supp $(BUILD)/test_plugin $(abspath $(BUILD)/$(PLUGIN))
	$(BUILD)/test_client
	$(BUILD)/test_route_switch
	$(BUILD)/test_mixer
	$(BUILD)/test_state
	$(BUILD)/test_meter
	$(BUILD)/test_bluetooth
	$(BUILD)/test_config
	$(BUILD)/test_help
	MIXER_BIN=$(BUILD)/mixer $(PYTHON) -I tests/test_cli.py
	MIXER_BIN=$(BUILD)/mixer $(PYTHON) -I tests/test_ui.py
	$(BUILD)/test_routing
	MIXER_DAEMON_BIN=$(BUILD)/mixer-daemon MIXER_BIN=$(BUILD)/mixer $(PYTHON) -I tests/test_units.py

$(BUILD)/test_ring: tests/test_ring.c src/ring.c include/mixer_gpd/ring.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ \
		tests/test_ring.c src/ring.c -pthread

$(BUILD)/test_engine: tests/test_engine.c src/engine.c include/mixer_gpd/engine.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_engine.c src/engine.c -lm

$(BUILD)/test_proto: tests/test_proto.c src/proto.c include/mixer_gpd/proto.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_proto.c src/proto.c

SERVER_SOURCES := src/server.c src/proto.c src/ring.c src/engine.c

$(BUILD)/test_server: tests/test_server.c $(SERVER_SOURCES) include/mixer_gpd/server.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_server.c $(SERVER_SOURCES) -lm -pthread

$(BUILD)/test_daemon: tests/test_daemon.c src/proto.c src/ring.c $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_daemon.c src/proto.c src/ring.c

# The daemon the tests drive, with the sanitizers too: SANITIZE=thread checks
# its threads against each other.
$(BUILD)/test-mixer-daemon: $(DAEMON_SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ $(DAEMON_SOURCES) $(ALSA_LIBS) -lm -pthread

# A PCM that is slow, stuck or refused when a test tells it to.
$(BUILD)/$(STUB): tests/stub_pcm.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(LDFLAGS) -fPIC -DPIC -shared \
		-o $@ tests/stub_pcm.c $(ALSA_LIBS)

# A sound card with one volume.
$(BUILD)/$(STUB_CTL): tests/stub_ctl.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(LDFLAGS) -fPIC -DPIC -shared \
		-o $@ tests/stub_ctl.c $(ALSA_LIBS)

$(BUILD)/test_plugin: tests/test_plugin.c $(SERVER_SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_plugin.c $(SERVER_SOURCES) $(ALSA_LIBS) -lm -pthread

$(BUILD)/test_client: tests/test_client.c src/client.c $(SERVER_SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_client.c src/client.c $(SERVER_SOURCES) -lm -pthread

WRAPS := -Wl,--wrap=snd_hctl_elem_info,--wrap=snd_ctl_elem_info_get_count,--wrap=snd_ctl_elem_info_get_type,--wrap=snd_hctl_elem_read,--wrap=snd_hctl_elem_write

$(BUILD)/test_route_switch: tests/test_route_switch.c src/route_switch.c $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) $(WRAPS) -o $@ tests/test_route_switch.c src/route_switch.c $(ALSA_LIBS)

MIXER_SOURCES := src/mixer.c src/route_switch.c src/client.c src/proto.c src/bluetooth.c

$(BUILD)/test_mixer: tests/test_mixer.c $(MIXER_SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_mixer.c $(MIXER_SOURCES) $(ALSA_LIBS)

$(BUILD)/test_state: tests/test_state.c src/state.c $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_state.c src/state.c $(ALSA_LIBS)

$(BUILD)/test_meter: tests/test_meter.c src/meter.c $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -Wl,--wrap=snd_pcm_start,--wrap=snd_pcm_readi -o $@ \
		tests/test_meter.c src/meter.c $(ALSA_LIBS) -lm -pthread

$(BUILD)/test_bluetooth: tests/test_bluetooth.c src/bluetooth.c include/mixer_gpd/bluetooth.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_bluetooth.c src/bluetooth.c

CONFIG_SOURCES := src/config.c $(BUILD)/toml_bridge.o

$(BUILD)/test_config: tests/test_config.c $(CONFIG_SOURCES) $(HEADERS) $(CTUI_DEP) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CTUI_CFLAGS) $(NCURSES_CFLAGS) $(JSON_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_config.c $(CONFIG_SOURCES) \
		$(CTUI_LIBS) $(NCURSES_LIBS) $(JSON_LIBS) $(CXXLIBS)

$(BUILD)/test_help: tests/test_help.c src/help.c $(CONFIG_SOURCES) $(HEADERS) $(CTUI_DEP) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CTUI_CFLAGS) $(NCURSES_CFLAGS) $(JSON_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_help.c src/help.c $(CONFIG_SOURCES) \
		$(CTUI_LIBS) $(NCURSES_LIBS) $(JSON_LIBS) $(CXXLIBS)

$(BUILD)/test_routing: tests/test_routing.c routing/99-mixer.conf | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ALSA_CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ tests/test_routing.c $(ALSA_LIBS)

format: ## Format the sources with clang-format.
	clang-format -i $(SOURCES)

format-check: ## Check the formatting without modifying files.
	clang-format --dry-run -Werror $(SOURCES)

lint: $(CTUI_DEP) ## Analyse the sources with clang-tidy.
	clang-tidy --quiet $(filter %.c,$(SOURCES)) -- $(CPPFLAGS) $(ALSA_CFLAGS) $(CTUI_CFLAGS) $(NCURSES_CFLAGS) $(JSON_CFLAGS) -std=c17 -Iinclude
	clang-tidy --quiet $(filter %.cpp,$(SOURCES)) -- $(CPPFLAGS) $(JSON_CFLAGS) -std=c++11 -Iinclude

install: all ## Install under PREFIX, honouring DESTDIR.
	install -Dm755 $(BUILD)/mixer $(DESTDIR)$(PREFIX)/bin/mixer
	install -Dm755 $(BUILD)/mixer-daemon $(DESTDIR)$(PREFIX)/bin/mixer-daemon
	install -Dm755 $(BUILD)/$(PLUGIN) $(DESTDIR)$(ALSA_PLUGIN_DIR)/$(PLUGIN)
	install -Dm644 routing/mixer-daemon.socket $(DESTDIR)$(PREFIX)/lib/systemd/system/mixer-daemon.socket
	install -Dm644 routing/mixer-daemon.service $(DESTDIR)$(PREFIX)/lib/systemd/system/mixer-daemon.service
	install -Dm644 routing/mixer-state.service $(DESTDIR)$(PREFIX)/lib/systemd/system/mixer-state.service
	install -Dm644 sysusers/mixer.conf $(DESTDIR)$(PREFIX)/lib/sysusers.d/mixer.conf
	install -Dm644 routing/99-mixer.conf $(DESTDIR)$(SYSCONFDIR)/alsa/conf.d/99-mixer.conf
ifeq ($(DESTDIR),)
	# Create the user of the daemon and load the units at once; a failure
	# (no systemd, not root) only means these steps are left to the user.
	-systemd-sysusers $(PREFIX)/lib/sysusers.d/mixer.conf
	-systemctl daemon-reload
endif

uninstall: ## Remove the files installed under PREFIX.
	rm -f $(DESTDIR)$(PREFIX)/bin/mixer $(DESTDIR)$(PREFIX)/bin/mixer-daemon
	rm -f $(DESTDIR)$(ALSA_PLUGIN_DIR)/$(PLUGIN)
	rm -f $(DESTDIR)$(PREFIX)/lib/systemd/system/mixer-daemon.socket
	rm -f $(DESTDIR)$(PREFIX)/lib/systemd/system/mixer-daemon.service
	rm -f $(DESTDIR)$(PREFIX)/lib/systemd/system/mixer-state.service
	rm -f $(DESTDIR)$(PREFIX)/lib/sysusers.d/mixer.conf
	rm -f $(DESTDIR)$(SYSCONFDIR)/alsa/conf.d/99-mixer.conf
ifeq ($(DESTDIR),)
	-systemctl daemon-reload
endif

clean: ## Remove build artifacts.
	rm -rf $(BUILD)

help: ## Show the targets and the build options.
	@printf 'Usage: make [target] [VARIABLE=value ...]\n\nTargets:\n'
	@awk 'BEGIN {FS = ":.*## "} /^[a-zA-Z_-]+:.*## / {printf "  %-16s %s\n", $$1, $$2}' $(MAKEFILE_LIST)
	@printf '\nOptions:\n'
	@printf '  %-16s %s\n' \
		'CC' 'C compiler (default: cc).' \
		'CXX' 'C++ compiler of the toml11 bridge (g++, or clang++ with CC=clang).' \
		'CFLAGS' 'C compiler flags (default: -O2 plus the required C17 flags).' \
		'CXXFLAGS' 'C++ compiler flags (default: -O2 plus the required C++11 flags).' \
		'CPPFLAGS' 'Preprocessor flags; -D_GNU_SOURCE is added.' \
		'LDFLAGS' 'Linker flags.' \
		'CXXLIBS' 'C++ runtime of the tests linked by CC (default: -lstdc++).' \
		'WERROR' 'Flag turning warnings into errors (default: -Werror; empty keeps them warnings).' \
		'PKG_CONFIG' 'pkg-config executable (default: pkg-config).' \
		'CTUI_DIR' 'ctui checkout to build against (default: the installed ctui, else ../ctui).' \
		'PREFIX' 'Installation prefix (default: /usr/local).' \
		'SYSCONFDIR' 'Configuration directory of the ALSA definitions (default: /etc).' \
		'ALSA_PLUGIN_DIR' 'Directory of the ALSA plugin (default: PREFIX/lib/alsa-lib).' \
		'DESTDIR' 'Installation staging directory.' \
		'PYTHON' 'Python 3 executable of the command tests (default: python3).' \
		'SANITIZE' 'Test sanitizers (default: address,undefined; empty disables them).'
