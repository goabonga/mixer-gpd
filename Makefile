# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>

CC      ?= cc
CFLAGS  ?= -O2
WERROR  ?= -Werror
CFLAGS  += -std=c17 -Wall -Wextra -Wpedantic $(WERROR) -Iinclude
CPPFLAGS += -D_GNU_SOURCE
PREFIX  ?= /usr/local
BUILD   := build

.PHONY: all test clean install

all: $(BUILD)/mixer

$(BUILD)/mixer: src/main.c include/mixer_gpd/version.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/main.c

$(BUILD):
	mkdir -p $@

# Unit tests.
test: $(BUILD)/test_ring
	$(BUILD)/test_ring

$(BUILD)/test_ring: tests/test_ring.c src/ring.c include/mixer_gpd/ring.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -g $(LDFLAGS) -o $@ \
		tests/test_ring.c src/ring.c -pthread

install: all
	install -Dm755 $(BUILD)/mixer $(DESTDIR)$(PREFIX)/bin/mixer

clean:
	rm -rf $(BUILD)
