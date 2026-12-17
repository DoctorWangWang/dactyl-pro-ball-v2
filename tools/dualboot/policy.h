/* SPDX-License-Identifier: MIT
 * 选择器与 ZMK 模块共用的纯函数与结构定义（无任何 Zephyr/RTOS 依赖）。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "layout.h"

static inline uint32_t charybdis_crc32(const uint8_t *p, size_t len) {
    uint32_t crc = UINT32_MAX;
    while (len--) {
        crc ^= *p++;
        for (unsigned n = 0; n < 8; n++)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static inline bool charybdis_mode_record_valid(uint32_t a, uint32_t b) {
    return (a == CHARYBDIS_MODE_MAGIC || a == (CHARYBDIS_MODE_MAGIC | 1u)) && b == ~a;
}

static inline unsigned charybdis_read_mode(const volatile uint32_t *words, size_t count) {
    unsigned mode = 0;
    for (size_t i = 0; i + 1 < count; i += 2) {
        if (charybdis_mode_record_valid(words[i], words[i + 1])) mode = words[i] & 1u;
    }
    return mode;
}

static inline bool charybdis_vector_valid(uint32_t sp, uint32_t pc, uint32_t base, uint32_t end) {
    return sp > 0x20000000u && sp <= 0x20040000u && !(sp & 7u) &&
           (pc & 1u) && (pc & ~1u) >= base && (pc & ~1u) < end;
}

struct charybdis_image_descriptor {
    uint32_t mode, base, length, crc;
};

struct charybdis_image_table {
    uint32_t magic, version, count, reserved;
    struct charybdis_image_descriptor image[2];
};
