// SPDX-License-Identifier: MIT
/*
 * Central-side defaults for the keymap sync side channel.
 * Weak defaults live in their own translation unit so the strong override in
 * keymap-sync-dya is always linked in; a weak definition in central.c itself
 * would be inlined at -O2.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include "esb_link.h"

__weak bool esb_keymap_sync_uplink(uint8_t pipe, const uint8_t *frame, size_t length) {
    ARG_UNUSED(pipe);
    ARG_UNUSED(frame);
    ARG_UNUSED(length);
    return false;
}
