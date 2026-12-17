/*
 * Copyright (c) 2026 cormoran
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Weak persistence hook called after a record under the "custom_settings"
 * settings subtree was written or deleted successfully.
 *
 * `name` is the full settings storage name (e.g.
 * "custom_settings/cormoran__runtime_macro/macro/#0"); `data`/`len` is the raw
 * persisted payload (valid only during the call) and `present` is false for a
 * deletion (data == NULL, len == 0). The default implementation is a no-op in
 * custom_settings_sync_stub.c; the keymap-sync-dya module overrides it to
 * mirror runtime macro / combo edits between the wired/BLE image and the 2.4G
 * dongle.
 */
void zmk_custom_settings_sync_on_persist(const char *name, const uint8_t *data, size_t len,
                                         bool present);

/*
 * Weak hook called after a scope reset finished. `custom_subsystem_id` is NULL
 * for a full reset of every custom setting (Studio "reset all settings"), or
 * the subsystem id when a whole subsystem was reset.
 */
void zmk_custom_settings_sync_on_reset_scope(const char *custom_subsystem_id);
