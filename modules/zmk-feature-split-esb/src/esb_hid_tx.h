// Copyright 2026 The ZMK Contributors
// SPDX-License-Identifier: MIT

/*
 * Central-side 2.4G HID output.
 *
 * The dongle is the radio initiator: it periodically sends a poll packet. This
 * device (split central, ESB PRX) answers each poll with the current HID state
 * in the ACK payload. The dongle replays that payload as USB HID.
 *
 * The model is state synchronisation rather than event queueing: the dongle
 * always receives the newest report, so a lost poll or a lost ACK self-heals on
 * the next poll instead of leaving a stuck key.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* On-air layout of one poll answer, carried in an ESB ACK payload.
 *
 *   0      magic
 *   1      version
 *   2      flags (which sections are valid)
 *   3..10  keyboard body: modifiers, reserved, keys[6]  (HKRO, 8 bytes)
 *   11     mouse buttons
 *   12..19 mouse motion: d_x, d_y, scroll_y, scroll_x   (int16 little endian)
 *   20..21 consumer usage                               (uint16 little endian)
 */
#define ESB_HID_BLOB_MAGIC 0xA5
#define ESB_HID_BLOB_VERSION 0x01
#define ESB_HID_BLOB_SIZE 22

#define ESB_HID_BLOB_OFF_FLAGS 2
#define ESB_HID_BLOB_OFF_KEYBOARD 3
#define ESB_HID_BLOB_OFF_MOUSE_BUTTONS 11
#define ESB_HID_BLOB_OFF_MOUSE_MOTION 12
#define ESB_HID_BLOB_OFF_CONSUMER 20

#define ESB_HID_FLAG_KEYBOARD BIT(0)
#define ESB_HID_FLAG_MOUSE BIT(1)
#define ESB_HID_FLAG_CONSUMER BIT(2)

/* 4-byte poll request sent by the dongle, distinct from any split event tag. */
#define ESB_HID_POLL_MAGIC 0xA5
#define ESB_HID_POLL_CMD 0x50
#define ESB_HID_POLL_SIZE 4

/* A dongle that stopped polling this long is treated as absent. */
#define ESB_HID_POLL_TIMEOUT_MS 2000

/* Returns true when the packet was a poll and has been consumed. */
bool esb_hid_tx_handle_poll(uint8_t pipe, const uint8_t *data, size_t length);

/* Endpoint API consumed by src/endpoints.c. */
bool zmk_esb_hid_is_ready(void);
int zmk_esb_hid_send_keyboard_report(void);
int zmk_esb_hid_send_consumer_report(void);
int zmk_esb_hid_send_mouse_report(void);
