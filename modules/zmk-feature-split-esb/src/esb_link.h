// Copyright 2026 Roman Kuzmitskii (@damex)
// SPDX-License-Identifier: MIT

/*
 * Single-device ESB radio layer: whole packets in and out, no framing or
 * reassembly (ESB delivers discrete CRC-checked packets).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One received packet, handed up in thread context (not the radio ISR).
 * Central: event from the peripheral on pipe.
 * Peripheral: command rode back on an ACK, pipe is its own. */
typedef void (*esb_link_rx_callback_t)(uint8_t pipe, const uint8_t *data, size_t length);

/* Initialize radio for this device's role.
 * Central: PRX, starts listening.
 * Peripheral: PTX, idle until first send. */
int esb_link_init(esb_link_rx_callback_t callback);

/* Central: re-enable restarts RX.
 * Peripheral: re-enable restarts hop work only. */
int esb_link_set_enabled(bool enabled);

#if !defined(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
/* Peripheral only.
 * Send one packet. ack == false is fire-and-forget: no ACK, so no reverse-channel
 * reply rides it. */
int esb_link_send(const uint8_t *data, size_t length, bool ack);

/* Peripheral only.
 * Send the acked keepalive, this device's state snapshot: hop-engine state byte,
 * pressed-position bitmap, battery level. */
void esb_link_send_keepalive(uint8_t state, const uint8_t *position_bitmap,
                             uint8_t battery_level);

/* Peripheral only.
 * Role layer's live pressed-position bitmap (ESB_KEEPALIVE_BITMAP_BYTES), defined in
 * peripheral.c and read by the keepalive tick. */
const uint8_t *esb_link_keepalive_bitmap(void);

/* Peripheral only.
 * Battery level for keepalives, ESB_KEEPALIVE_BATTERY_UNKNOWN when not reported.
 * Defined in peripheral.c. */
uint8_t esb_link_keepalive_battery_level(void);
#endif

#if defined(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
/* Central only.
 * Fill out_ids with the peripheral source ids (= pipe numbers).
 * Returns the count. */
uint8_t esb_link_source_ids(uint8_t *out_ids);

/* Central only.
 * Queue one packet to ride peripheral `pipe`'s next ACK back to it.
 * Returns -ENOBUFS if the reply queue is full. */
int esb_link_stage_reply(uint8_t pipe, const uint8_t *data, size_t length);

/* Central only.
 * 该 pipe 最近一包的空口 RSSI（dBm），esb_link_no_rssi 表示"还没收到过"。
 * 由 radio ISR 路径写入，接收器屏幕每 1s 读一次。 */
#define esb_link_no_rssi ((int8_t)INT8_MIN)
int8_t esb_link_last_rssi(uint8_t pipe);

/* Central only.
 * 窄带下行通道：把一小段状态塞进每个 peripheral 的下一次 ACK 回程。
 * ZMK 原生 relay 事件载荷约 134 字节，装不进 ACK payload（上限
 * CONFIG_ESB_MAX_PAYLOAD_LENGTH，这里 48），所以灯效这类小状态单独走这条。
 * 接收端由 peripheral.c 的 esb_small_reply_rx() 弱符号分发。 */
#define ESB_SMALL_REPLY_MAX 12
int esb_link_broadcast_small(uint8_t magic, const uint8_t *data, uint8_t length);

/* Central only.
 * 收到 pipe 的上行包 = 该 pipe 已经把上一次的 ACK 载荷取走了。
 * rx_done 据此把窄带状态再排一次，保证每只手在窗口期内都拿得到，
 * 又不会把 ACK FIFO 塞满。 */
void esb_link_note_pipe_rx(uint8_t pipe);
#endif

void process_ack_payload(const uint8_t *data, uint8_t length) ;

/* Peripheral side of the narrow downlink: defined weak in peripheral.c, overridden
 * by the module that actually wants the payload (e.g. rgb-effects-dya). */
void esb_small_reply_rx(uint8_t magic, const uint8_t *data, uint8_t length);

/* ---- Keymap sync side channel (optional keymap-sync-dya module) ----
 * Uplink frames (peripheral -> central) are standalone ESB packets whose first
 * byte is ESB_KEYMAP_SYNC_UP_TAG; they never collide with split events (small
 * type tags) or the keepalive (0xFF). Downlink frames (central -> peripheral)
 * ride ACK payloads and start with ESB_KEYMAP_SYNC_DOWN_TAG. Both carry the
 * tag in `frame[0]`; length includes it. */
#define ESB_KEYMAP_SYNC_UP_TAG 0xFE
#define ESB_KEYMAP_SYNC_DOWN_TAG 0xFD
#define ESB_KEYMAP_SYNC_FRAME_MAX CONFIG_ZMK_SPLIT_ESB_MAX_PAYLOAD

/* Peripheral: weak default in esb_small_reply.c, strong in keymap-sync-dya. */
void esb_keymap_sync_rx(const uint8_t *frame, uint8_t length);

#if defined(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
/* Central: weak default in esb_sync_stub.c, strong in keymap-sync-dya.
 * Return true when the frame was consumed. */
bool esb_keymap_sync_uplink(uint8_t pipe, const uint8_t *frame, size_t length);
#endif