/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: MIT
 *
 * Commands for the `zmk,behavior-rgb-effects` behavior (param1).
 */

#pragma once

#define RGB_FX_TOG 0
#define RGB_FX_ON 1
#define RGB_FX_OFF 2
#define RGB_FX_EFF 3 /* next effect */
#define RGB_FX_EFR 4 /* previous effect */
#define RGB_FX_BRI 5 /* brightness up */
#define RGB_FX_BRD 6 /* brightness down */
#define RGB_FX_SPI 7 /* speed up */
#define RGB_FX_SPD 8 /* speed down */
#define RGB_FX_HUI 9 /* hue up */
#define RGB_FX_HUD 10 /* hue down */
#define RGB_FX_SAI 11 /* saturation up */
#define RGB_FX_SAD 12 /* saturation down */
#define RGB_FX_VCT 13 /* VCC power toggle */
#define RGB_FX_VCO 14 /* VCC power on */
#define RGB_FX_VCF 15 /* VCC power off */

/* 直接选定第 N 种灯效（0..35），不需要在 EFF/EFR 里循环。
 * param1 = RGB_FX_SET_BASE + n，让 DYA / Studio 能把每种效果单独列出来选。 */
#define RGB_FX_SET_BASE 32
#define RGB_FX_SET(n) (RGB_FX_SET_BASE + (n))
