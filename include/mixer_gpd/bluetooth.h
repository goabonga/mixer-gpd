/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

/*
 * The client of the control socket of bluetooth-daemon, which owns the
 * Bluetooth headsets and speakers. It follows the audio devices the daemon
 * reports, and sends it the few commands the mixer needs. Nothing blocks, and
 * a daemon that is absent or that goes away is retried once a second: without
 * it the list of devices is simply empty.
 *
 * The daemon sends a snapshot of its state each time it changes, as
 * tab-separated lines ended by "end". Only the "audio" lines matter here:
 *
 *   audio <ADDR14> connecting|ready|streaming <volume> <name>
 *
 * Any other line, and any line that is malformed, is ignored.
 */

#ifndef MIXER_GPD_BLUETOOTH_H
#define MIXER_GPD_BLUETOOTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MG_BT_DEVICES_MAX 4
#define MG_BT_ADDR_LENGTH 14 /* hexadecimal digits of an address */
#define MG_BT_NAME_MAX 64
#define MG_BT_RETRY_MS 1000

typedef enum { MG_BT_CONNECTING, MG_BT_READY, MG_BT_STREAMING } mg_bt_state;

typedef struct {
	char addr[MG_BT_ADDR_LENGTH + 1]; /* as the daemon writes it */
	char name[MG_BT_NAME_MAX];
	mg_bt_state state;
	int volume; /* 0 to 100, or -1 when the daemon does not know it */
	/* 0 while connecting, then a number that grows with each device that
	 * gets ready; the ones of the first snapshot share theirs */
	unsigned int arrival;
} mg_bt_device;

typedef struct mg_bt mg_bt;

/* Milliseconds of a monotonic clock, what mg_bt_poll expects. */
uint64_t mg_bt_now(void);

/*
 * $MIXER_BLUETOOTH_SOCKET when it is set, else bluetooth.sock in
 * $BLUETOOTH_RUNTIME_DIR (an absolute path) or in /run/bluetooth, where the
 * daemon runs as a system service; NULL when the path does not fit.
 */
const char *mg_bt_default_path(char *buffer, size_t size);

/* path NULL is the default socket. Does not connect. */
mg_bt *mg_bt_create(const char *path);
void mg_bt_destroy(mg_bt *bt);

/*
 * Connects when it is time, reads what the daemon sent and updates the
 * devices. now is in milliseconds. Returns true while connected.
 */
bool mg_bt_poll(mg_bt *bt, uint64_t now);

bool mg_bt_connected(const mg_bt *bt);

/* True once a complete snapshot arrived on the current connection. */
bool mg_bt_synced(const mg_bt *bt);

/* The socket to wait on for input, or -1 when not connected. */
int mg_bt_descriptor(const mg_bt *bt);

/* The audio devices of the last complete snapshot, in the daemon's order. */
size_t mg_bt_count(const mg_bt *bt);
const mg_bt_device *mg_bt_device_at(const mg_bt *bt, size_t index);
const mg_bt_device *mg_bt_find(const mg_bt *bt, const char *addr);

/* The device that got ready last (the first one listed when several did at
 * once), or NULL when none is ready. */
const mg_bt_device *mg_bt_latest(const mg_bt *bt);

/*
 * The address of the 14 digits the daemon writes as people write it, the most
 * significant byte first: "112233445566" and the type 00 give
 * "66:55:44:33:22:11". out takes 18 bytes. False for a malformed address.
 */
#define MG_BT_ADDR_TEXT 18
bool mg_bt_address_text(const char *addr, char *out, size_t size);

/*
 * Commands. Each returns 0 once sent, -EINVAL for an address that is not 14
 * hexadecimal digits (or a percent outside 0 to 100), -ENOTCONN when the
 * daemon is not connected and -EAGAIN when its socket is full.
 */
int mg_bt_volume(mg_bt *bt, const char *addr, int percent);
int mg_bt_connect_device(mg_bt *bt, const char *addr);
int mg_bt_disconnect_device(mg_bt *bt, const char *addr);

/*
 * Shows percent as the volume of a device until the next snapshot, for a
 * volume just sent that the daemon has not reported yet.
 */
void mg_bt_note_volume(mg_bt *bt, const char *addr, int percent);

#endif /* MIXER_GPD_BLUETOOTH_H */
