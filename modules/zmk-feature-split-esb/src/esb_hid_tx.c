// Copyright 2026 The ZMK Contributors
// SPDX-License-Identifier: MIT

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/endpoints.h>
#include <zmk/hid.h>

#include "esb_hid_tx.h"
#include "esb_link.h"

LOG_MODULE_DECLARE(zmk_split_esb, CONFIG_ZMK_SPLIT_ESB_LOG_LEVEL);

/* The blob layout below hard-codes HKRO (8-byte body) and a 16-bit consumer
 * usage. Bail out at build time rather than shipping a garbled report. */
BUILD_ASSERT(sizeof(struct zmk_hid_keyboard_report_body) == 8,
             "2.4G HID blob assumes an HKRO keyboard body");
BUILD_ASSERT(IS_ENABLED(CONFIG_ZMK_HID_CONSUMER_REPORT_USAGES_FULL),
             "2.4G HID blob assumes 16-bit consumer usages");

static int64_t last_poll_ms;

bool zmk_esb_hid_is_ready(void) {
    if (last_poll_ms == 0) {
        return false;
    }
    return (k_uptime_get() - last_poll_ms) < ESB_HID_POLL_TIMEOUT_MS;
}

#if IS_ENABLED(CONFIG_ZMK_POINTING)
static void put_i16(uint8_t *out, int16_t value) {
    sys_put_le16((uint16_t)value, out);
}

static void mouse_report_take(struct zmk_hid_mouse_report_body *body) {
    struct zmk_hid_mouse_report *report = zmk_hid_get_mouse_report();
    *body = report->body;

    /* Motion is a delta: clear it after handing it to the radio, otherwise the
     * next poll would replay the same movement and the cursor would run away. */
    report->body.d_x = 0;
    report->body.d_y = 0;
    report->body.d_scroll_x = 0;
    report->body.d_scroll_y = 0;
}
#endif

bool esb_hid_tx_handle_poll(uint8_t pipe, const uint8_t *data, size_t length) {
    if (length != ESB_HID_POLL_SIZE) {
        return false;
    }
    if (data[0] != ESB_HID_POLL_MAGIC || data[1] != ESB_HID_POLL_CMD) {
        return false;
    }

    last_poll_ms = k_uptime_get();

    uint8_t blob[ESB_HID_BLOB_SIZE] = {0};
    blob[0] = ESB_HID_BLOB_MAGIC;
    blob[1] = ESB_HID_BLOB_VERSION;

    struct zmk_hid_keyboard_report *keyboard = zmk_hid_get_keyboard_report();
    blob[ESB_HID_BLOB_OFF_FLAGS] |= ESB_HID_FLAG_KEYBOARD;
    memcpy(&blob[ESB_HID_BLOB_OFF_KEYBOARD], &keyboard->body, sizeof(keyboard->body));

#if IS_ENABLED(CONFIG_ZMK_POINTING)
    struct zmk_hid_mouse_report_body mouse;
    mouse_report_take(&mouse);

    blob[ESB_HID_BLOB_OFF_FLAGS] |= ESB_HID_FLAG_MOUSE;
    blob[ESB_HID_BLOB_OFF_MOUSE_BUTTONS] = (uint8_t)mouse.buttons;
    put_i16(&blob[ESB_HID_BLOB_OFF_MOUSE_MOTION + 0], mouse.d_x);
    put_i16(&blob[ESB_HID_BLOB_OFF_MOUSE_MOTION + 2], mouse.d_y);
    put_i16(&blob[ESB_HID_BLOB_OFF_MOUSE_MOTION + 4], mouse.d_scroll_y);
    put_i16(&blob[ESB_HID_BLOB_OFF_MOUSE_MOTION + 6], mouse.d_scroll_x);
#endif

    struct zmk_hid_consumer_report *consumer = zmk_hid_get_consumer_report();
    blob[ESB_HID_BLOB_OFF_FLAGS] |= ESB_HID_FLAG_CONSUMER;
    sys_put_le16((uint16_t)consumer->body.keys[0], &blob[ESB_HID_BLOB_OFF_CONSUMER]);

    int err = esb_link_stage_reply(pipe, blob, sizeof(blob));
    if (err) {
        LOG_DBG("Failed to stage HID answer on pipe %u: %d", pipe, err);
    }

    return true;
}

/* Report content is pulled by the next poll, so these hooks only need to
 * succeed. An error here would make ZMK clear the reports and mask the real
 * state. */
int zmk_esb_hid_send_keyboard_report(void) { return 0; }

int zmk_esb_hid_send_consumer_report(void) { return 0; }

int zmk_esb_hid_send_mouse_report(void) { return 0; }
