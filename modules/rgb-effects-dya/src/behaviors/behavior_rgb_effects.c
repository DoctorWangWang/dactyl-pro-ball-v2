/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_behavior_rgb_effects

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zephyr/logging/log.h>

#include <dt-bindings/zmk/rgb_effects.h>
#include <zmk/rgb_effects.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_keymap_binding_pressed(struct zmk_behavior_binding *binding,
                                     struct zmk_behavior_binding_event event) {
    switch (binding->param1) {
    case RGB_FX_TOG:
        return zmk_rgb_effects_toggle();
    case RGB_FX_ON:
        return zmk_rgb_effects_on();
    case RGB_FX_OFF:
        return zmk_rgb_effects_off();
    case RGB_FX_EFF:
        return zmk_rgb_effects_cycle_effect(1);
    case RGB_FX_EFR:
        return zmk_rgb_effects_cycle_effect(-1);
    case RGB_FX_BRI:
        return zmk_rgb_effects_change_brightness(1);
    case RGB_FX_BRD:
        return zmk_rgb_effects_change_brightness(-1);
    case RGB_FX_SPI:
        return zmk_rgb_effects_change_speed(1);
    case RGB_FX_SPD:
        return zmk_rgb_effects_change_speed(-1);
    case RGB_FX_HUI:
        return zmk_rgb_effects_change_hue(1);
    case RGB_FX_HUD:
        return zmk_rgb_effects_change_hue(-1);
    case RGB_FX_SAI:
        return zmk_rgb_effects_change_sat(1);
    case RGB_FX_SAD:
        return zmk_rgb_effects_change_sat(-1);
    case RGB_FX_VCT:
        return zmk_rgb_effects_vcc_toggle();
    case RGB_FX_VCO:
        return zmk_rgb_effects_vcc_on();
    case RGB_FX_VCF:
        return zmk_rgb_effects_vcc_off();
    default:
        /* 直接选定灯效：param1 = RGB_FX_SET_BASE + 效果编号 */
        if (binding->param1 >= RGB_FX_SET_BASE &&
            binding->param1 < RGB_FX_SET_BASE + ZMK_RGB_EFFECTS_EFFECT_COUNT) {
            return zmk_rgb_effects_select_effect((int)(binding->param1 - RGB_FX_SET_BASE));
        }
        break;
    }

    return -ENOTSUP;
}

static int on_keymap_binding_released(struct zmk_behavior_binding *binding,
                                      struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)

/* Lets ZMK Studio / DYA Studio render a command picker for param1. Without
 * this the editor has no idea what a valid value is and cannot write a
 * usable binding. */
/* 每种效果单独一条候选值，让 DYA 的候选列表能直接点选，不必用 EFF/EFR 循环。 */
#define RGB_FX_EFFECT_VALUE(n, name)                                                               \
    {                                                                                              \
        .display_name = "Effect: " name,                                                           \
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,                                               \
        .value = RGB_FX_SET(n),                                                                    \
    },

static const struct behavior_parameter_value_metadata rgb_fx_values[] = {
    {
        .display_name = "Toggle On/Off",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_TOG,
    },
    {
        .display_name = "Turn On",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_ON,
    },
    {
        .display_name = "Turn Off",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_OFF,
    },
    {
        .display_name = "Next Effect",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_EFF,
    },
    {
        .display_name = "Previous Effect",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_EFR,
    },
    {
        .display_name = "Brightness Up",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_BRI,
    },
    {
        .display_name = "Brightness Down",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_BRD,
    },
    {
        .display_name = "Speed Up",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_SPI,
    },
    {
        .display_name = "Speed Down",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_SPD,
    },
    {
        .display_name = "Hue Up",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_HUI,
    },
    {
        .display_name = "Hue Down",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_HUD,
    },
    {
        .display_name = "Saturation Up",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_SAI,
    },
    {
        .display_name = "Saturation Down",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_SAD,
    },
    {
        .display_name = "VCC Power Toggle",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_VCT,
    },
    {
        .display_name = "VCC Power On",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_VCO,
    },
    {
        .display_name = "VCC Power Off",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE,
        .value = RGB_FX_VCF,
    },
    RGB_FX_EFFECT_VALUE(0, "Solid")
    RGB_FX_EFFECT_VALUE(1, "Breathe")
    RGB_FX_EFFECT_VALUE(2, "Comet")
    RGB_FX_EFFECT_VALUE(3, "Ripple")
    RGB_FX_EFFECT_VALUE(4, "Gradient")
    RGB_FX_EFFECT_VALUE(5, "Zipper")
    RGB_FX_EFFECT_VALUE(6, "Twinkle")
    RGB_FX_EFFECT_VALUE(7, "Heartbeat")
    RGB_FX_EFFECT_VALUE(8, "Rainbow Wave")
    RGB_FX_EFFECT_VALUE(9, "Rainbow Cycle")
    RGB_FX_EFFECT_VALUE(10, "Meteor")
    RGB_FX_EFFECT_VALUE(11, "Meteor Shower")
    RGB_FX_EFFECT_VALUE(12, "Breathing Rainbow")
    RGB_FX_EFFECT_VALUE(13, "Wave")
    RGB_FX_EFFECT_VALUE(14, "Knight")
    RGB_FX_EFFECT_VALUE(15, "Cylon")
    RGB_FX_EFFECT_VALUE(16, "Strobe")
    RGB_FX_EFFECT_VALUE(17, "Lightning")
    RGB_FX_EFFECT_VALUE(18, "Fire")
    RGB_FX_EFFECT_VALUE(19, "Ice")
    RGB_FX_EFFECT_VALUE(20, "Aurora")
    RGB_FX_EFFECT_VALUE(21, "Plasma")
    RGB_FX_EFFECT_VALUE(22, "Sparkle")
    RGB_FX_EFFECT_VALUE(23, "Random Hue")
    RGB_FX_EFFECT_VALUE(24, "Lava")
    RGB_FX_EFFECT_VALUE(25, "Ocean")
    RGB_FX_EFFECT_VALUE(26, "Pinwheel")
    RGB_FX_EFFECT_VALUE(27, "Digital Rain")
    RGB_FX_EFFECT_VALUE(28, "Christmas")
    RGB_FX_EFFECT_VALUE(29, "Color Wipe")
    RGB_FX_EFFECT_VALUE(30, "Rainbow Spiral")
    RGB_FX_EFFECT_VALUE(31, "Disco")
    RGB_FX_EFFECT_VALUE(32, "Split")
    RGB_FX_EFFECT_VALUE(33, "Zigzag")
    RGB_FX_EFFECT_VALUE(34, "Chain")
    RGB_FX_EFFECT_VALUE(35, "Firefly")
};

#undef RGB_FX_EFFECT_VALUE

static const struct behavior_parameter_metadata_set rgb_fx_set = {
    .param1_values = rgb_fx_values,
    .param1_values_len = ARRAY_SIZE(rgb_fx_values),
};

static const struct behavior_parameter_metadata rgb_fx_metadata = {
    .sets_len = 1,
    .sets = &rgb_fx_set,
};

#endif // IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)

static const struct behavior_driver_api behavior_rgb_effects_driver_api = {
    .binding_pressed = on_keymap_binding_pressed,
    .binding_released = on_keymap_binding_released,
    .locality = BEHAVIOR_LOCALITY_GLOBAL,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .parameter_metadata = &rgb_fx_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
                        &behavior_rgb_effects_driver_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
