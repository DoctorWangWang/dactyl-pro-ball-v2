/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: MIT
 *
 * &factory_reset — key-triggered equivalent of flashing a settings-reset image.
 *
 * Pressing the key erases the whole settings flash partition (BLE bonds, split
 * peer address, layer/RGB settings) and reboots. On a split keyboard the
 * central also relays the request to the peripheral via a split relay event so
 * that both halves end up unpaired and can be paired again from scratch.
 */

#define DT_DRV_COMPAT zmk_behavior_factory_reset

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log.h>

#include <drivers/behavior.h>
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/settings.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

/* --- split relay: central asks the peripheral to wipe itself too --------- */

struct zmk_factory_reset_ev {
    uint8_t source;
};

ZMK_EVENT_DECLARE(zmk_factory_reset_ev);
ZMK_EVENT_IMPL(zmk_factory_reset_ev);

#define FACTORY_RESET_CENTRAL_DELAY_MS 1000 /* let the relay reach the other half */
#define FACTORY_RESET_PERIPHERAL_DELAY_MS 300

static void factory_reset_work_handler(struct k_work *work) {
    LOG_WRN("factory_reset: erasing settings partition, rebooting");
    int rc = zmk_settings_erase();
    if (rc < 0) {
        LOG_ERR("factory_reset: erase failed (%d)", rc);
    }
    k_msleep(100);
    sys_reboot(SYS_REBOOT_COLD);
}

K_WORK_DELAYABLE_DEFINE(factory_reset_work, factory_reset_work_handler);

static void factory_reset_schedule(uint32_t delay_ms) {
    k_work_reschedule(&factory_reset_work, K_MSEC(delay_ms));
}

/* --- behavior ------------------------------------------------------------ */

static int on_keymap_binding_pressed(struct zmk_behavior_binding *binding,
                                     struct zmk_behavior_binding_event event) {
#if IS_ENABLED(CONFIG_ZMK_SPLIT) && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) &&                 \
    IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
    /* Ask the peripheral to wipe as well; without this only the central half
     * loses its bond and re-pairing still fails. */
    struct zmk_factory_reset_ev ev = {.source = ZMK_RELAY_EVENT_SOURCE_SELF};
    raise_zmk_factory_reset_ev(ev);
    factory_reset_schedule(FACTORY_RESET_CENTRAL_DELAY_MS);
#else
    factory_reset_schedule(10);
#endif
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_keymap_binding_released(struct zmk_behavior_binding *binding,
                                      struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
static int factory_reset_event_listener(const zmk_event_t *eh) {
    const struct zmk_factory_reset_ev *ev = as_zmk_factory_reset_ev(eh);
    if (ev == NULL) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    if (ev->source == ZMK_RELAY_EVENT_SOURCE_SELF) {
        /* Locally raised event on the central — already handled above. */
        return ZMK_EV_EVENT_BUBBLE;
    }
    factory_reset_schedule(FACTORY_RESET_PERIPHERAL_DELAY_MS);
    return ZMK_EV_EVENT_HANDLED;
}

ZMK_LISTENER(factory_reset, factory_reset_event_listener);
ZMK_SUBSCRIPTION(factory_reset, zmk_factory_reset_ev);
#endif

static const struct behavior_driver_api behavior_factory_reset_driver_api = {
    .binding_pressed = on_keymap_binding_pressed,
    .binding_released = on_keymap_binding_released,
    .locality = BEHAVIOR_LOCALITY_GLOBAL,
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
                        &behavior_factory_reset_driver_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)
#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT) && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
ZMK_RELAY_EVENT_CENTRAL_TO_PERIPHERAL(zmk_factory_reset_ev, rst, source);
#endif
#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
ZMK_RELAY_EVENT_HANDLE(zmk_factory_reset_ev, rst, source);
#endif
#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
