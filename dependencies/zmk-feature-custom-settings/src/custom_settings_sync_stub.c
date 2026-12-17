// SPDX-License-Identifier: MIT
/*
 * Weak defaults for the custom-settings persistence hooks.
 *
 * Kept in their own translation unit so a strong override in a sync module is
 * actually linked in (a weak definition in custom_settings.c itself could be
 * inlined at -Os/O2).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <cormoran/zmk/custom_settings_sync.h>

__weak void zmk_custom_settings_sync_on_persist(const char *name, const uint8_t *data, size_t len,
                                                bool present) {
    ARG_UNUSED(name);
    ARG_UNUSED(data);
    ARG_UNUSED(len);
    ARG_UNUSED(present);
}

__weak void zmk_custom_settings_sync_on_reset_scope(const char *custom_subsystem_id) {
    ARG_UNUSED(custom_subsystem_id);
}
