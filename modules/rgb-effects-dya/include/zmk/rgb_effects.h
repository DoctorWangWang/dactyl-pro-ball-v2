/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#define ZMK_RGB_EFFECTS_EFFECT_COUNT 36

/*
 * Effect indices. Keep in sync with the behavior metadata / documentation.
 *
 * 索引 0..31 的位置沿用旧表，只把 6 个与别的效果实质重复的项就地换成新效果
 * （这样 DYA 里"第几个效果"的含义不会整体漂移）：
 *   2  Spectrum      -> Comet           （原 Spectrum 与 Rainbow Cycle 同为全条统一色相滚动）
 *   3  Swirl         -> Ripple          （原 Swirl 公式与 Rainbow Wave 完全相同）
 *   5  Chase         -> Zipper          （原 Chase 与 Knight 同为单亮点带尾）
 *   7  Candle        -> Heartbeat       （原 Candle 与 Fire 同为随机暖色亮度）
 *   17 Hyper Strobe  -> Lightning       （原 Hyper Strobe 与 Strobe 只差刷新频率）
 *   27 Scanner       -> Digital Rain    （原 Scanner 与 Knight 同为单点扫描）
 * 32..35 为全新追加。
 */
enum zmk_rgb_effects_effect {
    ZMK_RGB_EFFECT_SOLID = 0,
    ZMK_RGB_EFFECT_BREATHE = 1,
    ZMK_RGB_EFFECT_COMET = 2,
    ZMK_RGB_EFFECT_RIPPLE = 3,
    ZMK_RGB_EFFECT_GRADIENT = 4,
    ZMK_RGB_EFFECT_ZIPPER = 5,
    ZMK_RGB_EFFECT_TWINKLE = 6,
    ZMK_RGB_EFFECT_HEARTBEAT = 7,
    ZMK_RGB_EFFECT_RAINBOW_WAVE = 8,
    ZMK_RGB_EFFECT_RAINBOW_CYCLE = 9,
    ZMK_RGB_EFFECT_METEOR = 10,
    ZMK_RGB_EFFECT_METEOR_SHOWER = 11,
    ZMK_RGB_EFFECT_BREATHING_RAINBOW = 12,
    ZMK_RGB_EFFECT_WAVE = 13,
    ZMK_RGB_EFFECT_KNIGHT = 14,
    ZMK_RGB_EFFECT_CYLON = 15,
    ZMK_RGB_EFFECT_STROBE = 16,
    ZMK_RGB_EFFECT_LIGHTNING = 17,
    ZMK_RGB_EFFECT_FIRE = 18,
    ZMK_RGB_EFFECT_ICE = 19,
    ZMK_RGB_EFFECT_AURORA = 20,
    ZMK_RGB_EFFECT_PLASMA = 21,
    ZMK_RGB_EFFECT_SPARKLE = 22,
    ZMK_RGB_EFFECT_RANDOM_HUE = 23,
    ZMK_RGB_EFFECT_LAVA = 24,
    ZMK_RGB_EFFECT_OCEAN = 25,
    ZMK_RGB_EFFECT_PINWHEEL = 26,
    ZMK_RGB_EFFECT_DIGITAL_RAIN = 27,
    ZMK_RGB_EFFECT_CHRISTMAS = 28,
    ZMK_RGB_EFFECT_COLOR_WIPE = 29,
    ZMK_RGB_EFFECT_RAINBOW_SPIRAL = 30,
    ZMK_RGB_EFFECT_DISCO = 31,
    /* --- added: 4 new, visually distinct --- */
    ZMK_RGB_EFFECT_SPLIT = 32,
    ZMK_RGB_EFFECT_ZIGZAG = 33,
    ZMK_RGB_EFFECT_CHAIN = 34,
    ZMK_RGB_EFFECT_FIREFLY = 35,
};

/*
 * Public, wire-friendly view of the current state.
 * `on`  = animation enabled (software effect switch)
 * `vcc` = LED strip power switch (GPIO P0.30, high = powered)
 * Both must be true for the LEDs to light up.
 */
struct zmk_rgb_effects_state {
    bool on;
    bool vcc;
    uint8_t effect;     /* 0 .. EFFECT_COUNT-1 */
    uint8_t brightness; /* 0 .. 100 */
    uint8_t speed;      /* 1 .. 10 */
    uint16_t hue;       /* 0 .. 359 */
    uint8_t sat;        /* 0 .. 100 */
};

/* Effect switch (software) */
int zmk_rgb_effects_toggle(void);
int zmk_rgb_effects_on(void);
int zmk_rgb_effects_off(void);

/* VCC power switch (hardware GPIO) */
int zmk_rgb_effects_vcc_toggle(void);
int zmk_rgb_effects_vcc_on(void);
int zmk_rgb_effects_vcc_off(void);

/* Idle/sleep helpers: turn the strip off (or back on) WITHOUT touching the
 * persisted user state. zmk_rgb_effects_off() is a user intent and writes NVS;
 * these two are for "no one is using the keyboard right now" power saving, so
 * waking up returns to exactly the effect the user had chosen. */
void zmk_rgb_effects_blank(bool blank);
void zmk_rgb_effects_power_save(bool cut_vcc);

/* Parameters */
int zmk_rgb_effects_select_effect(int effect);
int zmk_rgb_effects_cycle_effect(int direction);
int zmk_rgb_effects_change_brightness(int direction);
int zmk_rgb_effects_change_speed(int direction);
int zmk_rgb_effects_change_hue(int direction);
int zmk_rgb_effects_change_sat(int direction);

/* Full-state get/set (also used by the split relay). */
int zmk_rgb_effects_get_state(struct zmk_rgb_effects_state *out);
int zmk_rgb_effects_set_state(const struct zmk_rgb_effects_state *in);
