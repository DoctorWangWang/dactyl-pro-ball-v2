// Copyright 2026
// SPDX-License-Identifier: MIT

/*
 * 窄带下行（central -> peripheral，走 ACK payload）的默认接收实现。
 *
 * 单独放一个编译单元是必需的：如果空实现和调用点（peripheral.c 的
 * process_ack_payload）在同一个 .c 里，GCC 在 -O2 下会把调用直接内联成这个空函数，
 * 链接器就算想用 rgb-effects-dya 提供的强符号也换不进去 —— 现象就是窄带包收到了
 * 但永远没人处理（左右灯效都不同步）。
 */

#include <stdint.h>

#include <zephyr/sys/util.h>

#include "esb_link.h"

__weak void esb_small_reply_rx(uint8_t magic, const uint8_t *data, uint8_t length) {
    ARG_UNUSED(magic);
    ARG_UNUSED(data);
    ARG_UNUSED(length);
}

__weak void esb_keymap_sync_rx(const uint8_t *frame, uint8_t length) {
    ARG_UNUSED(frame);
    ARG_UNUSED(length);
}
