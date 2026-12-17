/*
 * Weak defaults for the keymap-sync hooks declared in <zmk/keymap.h>.
 *
 * Kept in their own translation unit: a weak definition in keymap.c itself
 * would be inlined at -O2 and the strong override from the keymap-sync module
 * would never be called.
 */
#include <zephyr/toolchain.h>
#include <zephyr/sys/util.h>

#include <zmk/keymap.h>

__weak void zmk_keymap_sync_on_set(zmk_keymap_layer_id_t layer_id, uint16_t binding_idx,
                                   uint16_t storage_idx,
                                   const struct zmk_behavior_binding *binding) {
    ARG_UNUSED(layer_id);
    ARG_UNUSED(binding_idx);
    ARG_UNUSED(storage_idx);
    ARG_UNUSED(binding);
}

__weak void zmk_keymap_sync_on_save(int ret) { ARG_UNUSED(ret); }

__weak void zmk_keymap_sync_on_discard(void) {}

__weak void zmk_keymap_sync_flush_now(void) {}

__weak void zmk_keymap_sync_on_reset_settings(void) {}
