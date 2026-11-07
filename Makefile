# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>

CC      ?= cc
CFLAGS  ?= -O2
WERROR  ?= -Werror
CFLAGS  += -std=c17 -Wall -Wextra -Wpedantic $(WERROR) -Iinclude
CPPFLAGS += -D_GNU_SOURCE
PREFIX  ?= /usr/local
SANITIZE ?= address,undefined
# -fno-pie -no-pie: on linux-hardened a PIE lands inside the ASan shadow range.
SAN_FLAGS := -g -fno-pie -no-pie $(if $(SANITIZE),-fsanitize=$(SANITIZE) -fno-sanitize-recover=all)
SOURCES := $(wildcard src/*.c include/mixer_gpd/*.h tests/*.c)
BUILD   := build

.PHONY: all test format format-check lint clean install

all: $(BUILD)/mixer

$(BUILD)/mixer: src/main.c include/mixer_gpd/version.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/main.c

$(BUILD):
	mkdir -p $@

# Unit tests, built with the address and undefined behaviour sanitizers.
test: $(BUILD)/test_ring
	$(BUILD)/test_ring

$(BUILD)/test_ring: tests/test_ring.c src/ring.c include/mixer_gpd/ring.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SAN_FLAGS) \
		$(LDFLAGS) -o $@ \
		tests/test_ring.c src/ring.c -pthread

format:
	clang-format -i $(SOURCES)

format-check:
	clang-format --dry-run -Werror $(SOURCES)

lint:
	clang-tidy --quiet $(filter %.c,$(SOURCES)) -- $(CPPFLAGS) -std=c17 -Iinclude

install: all
	install -Dm755 $(BUILD)/mixer $(DESTDIR)$(PREFIX)/bin/mixer

clean:
	rm -rf $(BUILD)
