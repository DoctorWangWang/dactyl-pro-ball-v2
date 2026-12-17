// Copyright 2026 The ZMK Contributors
// SPDX-License-Identifier: MIT

/*
 * 2.4G dongle: the radio initiator.
 *
 * Every poll interval this device sends a 4-byte poll over ESB. The keyboard
 * (split central, ESB PRX) answers in the ACK payload with its current HID
 * state. That answer is replayed here as USB HID.
 *
 * Poll direction matters: the keyboard stays PRX so it never has to give up the
 * radio to transmit, which is what keeps the left half's key events flowing
 * uninterrupted.
 */

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <esb.h>

#include <zmk/hid.h>
#include <zmk/usb_hid.h>

LOG_MODULE_REGISTER(zmk_esb_dongle, CONFIG_ZMK_LOG_LEVEL);

/* Must match the keyboard side (modules/zmk-feature-split-esb/src/esb_hid_tx.h).
 * The keyboard listens on ESB pipe 1, which is base_address_1 with prefix 0xC2. */
#define DONGLE_BASE_ADDRESS {0xC2, 0xC2, 0xC2, 0xC2}
#define DONGLE_PREFIX {0xC2}

#define POLL_MAGIC 0xA5
#define POLL_CMD 0x50
#define POLL_SIZE 4

#define BLOB_MAGIC 0xA5
#define BLOB_VERSION 0x01
#define BLOB_SIZE 22

#define BLOB_OFF_FLAGS 2
#define BLOB_OFF_KEYBOARD 3
#define BLOB_OFF_MOUSE_BUTTONS 11
#define BLOB_OFF_MOUSE_MOTION 12
#define BLOB_OFF_CONSUMER 20

#define FLAG_KEYBOARD BIT(0)
#define FLAG_MOUSE BIT(1)
#define FLAG_CONSUMER BIT(2)

static const uint8_t base_address[] = DONGLE_BASE_ADDRESS;
static const uint8_t prefixes[] = DONGLE_PREFIX;

static K_TIMER_DEFINE(poll_timer, NULL, NULL);
static struct k_work poll_work;

static bool tx_in_flight;
static uint32_t polls_sent;
static uint32_t answers_received;

static struct zmk_hid_keyboard_report last_keyboard;
static struct zmk_hid_consumer_report last_consumer;
static bool have_last;

static void apply_hid_blob(const uint8_t *data, size_t length) {
    if (length < BLOB_SIZE || data[0] != BLOB_MAGIC || data[1] != BLOB_VERSION) {
        return;
    }

    uint8_t flags = data[BLOB_OFF_FLAGS];

    if (flags & FLAG_KEYBOARD) {
        struct zmk_hid_keyboard_report next;
        memcpy(&next, &last_keyboard, sizeof(next));
        memcpy(&next.body, &data[BLOB_OFF_KEYBOARD], sizeof(next.body));

        if (!have_last || memcmp(&next.body, &last_keyboard.body, sizeof(next.body)) != 0) {
            struct zmk_hid_keyboard_report *report = zmk_hid_get_keyboard_report();
            memcpy(&report->body, &next.body, sizeof(report->body));
            last_keyboard = next;
            zmk_usb_hid_send_keyboard_report();
        }
    }

#if IS_ENABLED(CONFIG_ZMK_POINTING)
    if (flags & FLAG_MOUSE) {
        int16_t dx = (int16_t)sys_get_le16(&data[BLOB_OFF_MOUSE_MOTION + 0]);
        int16_t dy = (int16_t)sys_get_le16(&data[BLOB_OFF_MOUSE_MOTION + 2]);
        int16_t scroll_y = (int16_t)sys_get_le16(&data[BLOB_OFF_MOUSE_MOTION + 4]);
        int16_t scroll_x = (int16_t)sys_get_le16(&data[BLOB_OFF_MOUSE_MOTION + 6]);
        uint8_t buttons = data[BLOB_OFF_MOUSE_BUTTONS];

        struct zmk_hid_mouse_report *report = zmk_hid_get_mouse_report();
        bool changed = report->body.buttons != buttons;

        report->body.buttons = buttons;
        if (dx || dy || scroll_x || scroll_y) {
            report->body.d_x = dx;
            report->body.d_y = dy;
            report->body.d_scroll_x = scroll_x;
            report->body.d_scroll_y = scroll_y;
            changed = true;
        }

        if (changed) {
            zmk_usb_hid_send_mouse_report();
            report->body.d_x = 0;
            report->body.d_y = 0;
            report->body.d_scroll_x = 0;
            report->body.d_scroll_y = 0;
        }
    }
#endif

    if (flags & FLAG_CONSUMER) {
        uint16_t usage = sys_get_le16(&data[BLOB_OFF_CONSUMER]);
        uint16_t previous =
            have_last ? (uint16_t)last_consumer.body.keys[0] : (uint16_t)0xFFFF;

        if (usage != previous) {
            struct zmk_hid_consumer_report *report = zmk_hid_get_consumer_report();
            report->body.keys[0] = usage;
            last_consumer.body.keys[0] = usage;
            zmk_usb_hid_send_consumer_report();
        }
    }

    have_last = true;
}

static void dongle_esb_evt_handler(const struct esb_evt *evt) {
    switch (evt->evt_id) {
    case ESB_EVENT_TX_SUCCESS: {
        tx_in_flight = false;

        /* In PTX mode the ACK payload arrives with the success event. */
        struct esb_payload rx;
        while (esb_read_rx_payload(&rx) == 0) {
            answers_received++;
            apply_hid_blob(rx.data, rx.length);
        }
        break;
    }

    case ESB_EVENT_TX_FAILED:
        /* Keyboard asleep or out of range: keep polling, nothing to report. */
        tx_in_flight = false;
        break;

    case ESB_EVENT_RX_RECEIVED: {
        struct esb_payload rx;
        while (esb_read_rx_payload(&rx) == 0) {
            answers_received++;
            apply_hid_blob(rx.data, rx.length);
        }
        break;
    }
    }
}

static void poll_work_handler(struct k_work *work) {
    if (tx_in_flight) {
        LOG_DBG("Skipping poll, previous TX still in flight");
        return;
    }

    struct esb_payload payload = {0};
    payload.length = POLL_SIZE;
    payload.pipe = 0;
    payload.noack = false;
    payload.data[0] = POLL_MAGIC;
    payload.data[1] = POLL_CMD;
    payload.data[2] = 0x00;
    payload.data[3] = 0x00;

    if (esb_write_payload(&payload) < 0) {
        LOG_DBG("Failed to queue poll payload");
        return;
    }

    tx_in_flight = true;
    polls_sent++;
    esb_start_tx();
}

static void poll_timer_handler(struct k_timer *timer) {
    ARG_UNUSED(timer);
    k_work_submit(&poll_work);
}

static int esb_dongle_init(void) {
    int err = esb_set_base_address_0(base_address);
    if (err) {
        LOG_ERR("esb_set_base_address_0 failed (%d)", err);
        return err;
    }

    err = esb_set_prefixes(prefixes, ARRAY_SIZE(prefixes));
    if (err) {
        LOG_ERR("esb_set_prefixes failed (%d)", err);
        return err;
    }

    struct esb_config config = ESB_DEFAULT_CONFIG;
    config.protocol = ESB_PROTOCOL_ESB_DPL;
    config.mode = ESB_MODE_PTX;
    config.event_handler = dongle_esb_evt_handler;
    config.bitrate = ESB_BITRATE_2MBPS;
    config.crc = ESB_CRC_16BIT;
    config.retransmit_count = 3;
    config.retransmit_delay = 600;
    config.payload_length = 32;
    config.selective_auto_ack = false;
    config.tx_mode = ESB_TXMODE_MANUAL;
    config.use_fast_ramp_up = false;

    err = esb_init(&config);
    if (err) {
        LOG_ERR("esb_init failed (%d)", err);
        return err;
    }

    k_work_init(&poll_work, poll_work_handler);
    k_timer_init(&poll_timer, poll_timer_handler, NULL);
    k_timer_start(&poll_timer, K_MSEC(CONFIG_ZMK_ESB_DONGLE_POLL_INTERVAL_MS),
                  K_MSEC(CONFIG_ZMK_ESB_DONGLE_POLL_INTERVAL_MS));

    LOG_INF("2.4G dongle polling every %d ms", CONFIG_ZMK_ESB_DONGLE_POLL_INTERVAL_MS);
    return 0;
}

SYS_INIT(esb_dongle_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
