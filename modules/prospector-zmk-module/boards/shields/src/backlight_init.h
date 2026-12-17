/*
 * Backlight brightness request used by the display-themes module
 * (src/dya_settings.c -> prospector_backlight_request).
 *
 * The upstream kbladewht ms2 hardware module exposes this in its
 * backlight_init.h; our copy only had the boot-time initialiser, so the
 * declaration and a thin setter live here.
 *
 * The value is a raw PWM level 0..100 (already inverted by the caller).
 */
#pragma once

#include <stdint.h>

void prospector_backlight_request(uint8_t level);
