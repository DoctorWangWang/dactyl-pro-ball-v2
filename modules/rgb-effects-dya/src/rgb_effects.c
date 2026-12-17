/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: MIT
 *
 * Self-contained WS2812 underglow engine with 36 effects, a hardware VCC
 * power switch (GPIO P0.30, active high) and split sync via a relay event.
 *
 * State lives in zmk-feature-custom-settings so it survives reboots. Unlike
 * the earlier Studio-RPC design, all runtime control now comes from keymap
 * behaviors (BEHAVIOR_LOCALITY_GLOBAL, executed on the central half). A
 * lightweight relay event broadcasts the full state to the peripheral so
 * both halves render the same effect, with no Studio RPC / notification
 * traffic on the shared transport.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <drivers/ext_power.h>
#include <zephyr/logging/log.h>

#include <cormoran/zmk/custom_settings.h>
#include <zmk/event_manager.h>
#include <zmk/workqueue.h>
#include <zmk/rgb_effects.h>

LOG_MODULE_REGISTER(rgb_effects, CONFIG_ZMK_LOG_LEVEL);

#if IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA_NO_STRIP)
/* 接收器/中央没有灯带：只把状态中继给左右手，不驱动 LED。 */
#define STRIP_NUM_PIXELS 1
#else
#if !DT_HAS_CHOSEN(zmk_underglow)
#error "A zmk,underglow chosen node must be declared"
#endif

#define STRIP_CHOSEN DT_CHOSEN(zmk_underglow)
#define STRIP_NUM_PIXELS DT_PROP(STRIP_CHOSEN, chain_length)
#endif

/* VCC power switch.
 * 原先只认 rgb_vcc 节点，但全仓没有定义它，于是编译期走了空实现——状态位在变、
 * 灯带供电从来没真正切过。现在优先复用 ZMK 的 ext_power 驱动（和 keymap 里的
 * &ext_power 共享同一份硬件状态，不会互相打架），没有 ext_power 时才退回专用 GPIO。
 * 接收器（NO_STRIP）不操作本地供电脚。 */
#if !IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA_NO_STRIP) &&                                             \
    (DT_NODE_EXISTS(DT_NODELABEL(rgb_vcc)) || DT_NODE_EXISTS(DT_NODELABEL(ext_power_dev)))
#define RGB_HAVE_VCC 1
#endif

#if DT_NODE_EXISTS(DT_NODELABEL(rgb_vcc))
#define RGB_VCC_SPEC GPIO_DT_SPEC_GET(DT_NODELABEL(rgb_vcc), gpios)
#elif DT_NODE_EXISTS(DT_NODELABEL(ext_power_dev))
/* ext_power_generic.c 在本工程里没生成设备实例（它的整个实现被
 * #if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) 包着，实际为 0），
 * 所以 DEVICE_DT_GET(ext_power_dev) 会留下 __device_dts_ord_16 未定义符号、
 * 链接直接失败；device_get_binding("EXT_POWER") 也永远拿到 NULL。
 * 真正能用的只有节点上这条 control-gpios —— 直接自己驱动 P0.30。 */
/* GPIO_DT_SPEC_GET 的 prop 参数要求去掉 -gpios 后缀，属性名是 control-gpios。 */
#define RGB_VCC_SPEC GPIO_DT_SPEC_GET(DT_NODELABEL(ext_power_dev), control_gpios)
#endif

#define HUE_MAX 360
#define SAT_MAX 100
#define BRT_MAX 100

#define RGB_EFFECTS_SETTINGS_ID "rgb_effects"

static const struct device *led_strip;
static struct led_rgb pixels[STRIP_NUM_PIXELS];

struct rgb_effects_state {
    bool on;
    bool vcc;
    uint8_t effect;
    uint8_t brightness;
    uint8_t speed;
    uint16_t hue;
    uint8_t sat;
    uint32_t step;
};

static struct rgb_effects_state state;

/* ---- helpers ---- */

static int abs_i(int x) { return x < 0 ? -x : x; }

static uint32_t fx_rand(uint32_t x) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

static uint32_t fx_rand_at(uint32_t i, uint32_t seed) {
    return fx_rand((i * 0x9E3779B9u) ^ (seed * 0x85EBCA6Bu) ^ 0xC2B2AE35u);
}

static struct led_rgb hsb_to_rgb(uint16_t h, uint8_t s, uint8_t b) {
    h %= HUE_MAX;
    uint8_t sector = h / 60;
    uint16_t f = ((h % 60) * 256U) / 60U; /* 0..255 fractional within sector */
    uint32_t v = (b * 255U) / 100U;
    uint32_t sat = (s * 256U) / 100U;

    uint32_t p = v * (256U - sat) / 256U;
    uint32_t q = v * (256U - ((f * sat) / 256U)) / 256U;
    uint32_t t = v * (256U - (((256U - f) * sat) / 256U)) / 256U;

    uint32_t r = 0, g = 0, bl = 0;
    switch (sector) {
    case 0: r = v; g = t; bl = p; break;
    case 1: r = q; g = v; bl = p; break;
    case 2: r = p; g = v; bl = t; break;
    case 3: r = p; g = q; bl = v; break;
    case 4: r = t; g = p; bl = v; break;
    default: r = v; g = p; bl = q; break;
    }
    return (struct led_rgb){ .r = (uint8_t)r, .g = (uint8_t)g, .b = (uint8_t)bl };
}

static void set_pixel(int i, uint16_t h, uint8_t s, uint8_t b) {
    pixels[i] = hsb_to_rgb(h, s, b);
}

static void blackout(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        pixels[i] = (struct led_rgb){ 0 };
    }
}

/* ---- 36 effects ---- */

static void fx_solid(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue, state.sat, 100);
    }
}

static void fx_breathe(void) {
    uint32_t p = state.step % 200;
    uint8_t b = (uint8_t)(p < 100 ? p : 200 - p);
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed;
}

/* 3 条彗星，速度与色相各不相同，各带一条渐隐长尾。
 * （替换原 Spectrum：它与 Rainbow Cycle 都是"整条统一色相滚动"，看不出区别。） */
static void fx_comet(void) {
    blackout();
    for (int c = 0; c < 3; c++) {
        uint32_t span = STRIP_NUM_PIXELS + 8;
        uint32_t pos = (state.step * (1 + (uint32_t)c) + (uint32_t)c * span / 3) % span;
        uint16_t h = state.hue + (uint16_t)(c * 100);
        for (int t = 0; t < 8; t++) {
            int idx = (int)pos - t;
            if (idx >= 0 && idx < STRIP_NUM_PIXELS) {
                set_pixel(idx, h, state.sat, (uint8_t)(100 - t * 13));
            }
        }
    }
    state.step += state.speed;
}

/* 从中间向两端扩散的同心波纹，三圈不同相位叠加。
 * （替换原 Swirl：它的公式和 Rainbow Wave 逐字相同。） */
static void fx_ripple(void) {
    int center = STRIP_NUM_PIXELS / 2;
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        int d = abs_i(i - center);
        uint8_t b = 0;
        for (int w = 0; w < 3; w++) {
            int phase = (int)((state.step * 2 + (uint32_t)w * 28) % 84);
            int off = abs_i(d * 3 - phase);
            if (off < 10) {
                uint8_t cand = (uint8_t)(100 - off * 10);
                if (cand > b) {
                    b = cand;
                }
            }
        }
        set_pixel(i, state.hue + (uint16_t)(d * 8), state.sat, b);
    }
    state.step += state.speed;
}

static void fx_gradient(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue + (uint32_t)i * 180 / STRIP_NUM_PIXELS + state.step,
                  state.sat, 100);
    }
    state.step += state.speed;
}

/* 拉链：两端同时向中间点亮，填满后再从中间退回。
 * （替换原 Chase：它与 Knight 同为"单个亮点带尾单向跑"，只是尾巴长度不同。） */
static void fx_zipper(void) {
    uint32_t half = (STRIP_NUM_PIXELS + 1) / 2;
    uint32_t span = half * 2;
    uint32_t p = state.step % span;
    uint32_t filled = p < half ? p : span - p;
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        int idx = i < (int)half ? i : STRIP_NUM_PIXELS - 1 - i;
        set_pixel(i, state.hue + (uint16_t)(idx * 10), state.sat,
                  (uint32_t)idx < filled ? 100 : 2);
    }
    state.step += state.speed;
}

static void fx_twinkle(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint8_t r = (uint8_t)(fx_rand_at(i, state.step / 3) & 0xFF);
        uint8_t b = r > 235 ? 100 : (r > 200 ? 45 : 4);
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed;
}

/* 心跳：两声短促脉冲后一段静默（保留很低的底光，不至于全黑）。
 * （替换原 Candle：它与 Fire 同为"每像素随机暖色亮度"，肉眼几乎分不出。） */
static void fx_heartbeat(void) {
    uint32_t p = state.step % 160;
    uint8_t b;
    if (p < 10) {
        b = (uint8_t)(p * 10); /* 第一跳，上升到 90 */
    } else if (p < 20) {
        b = (uint8_t)((20 - p) * 9);
    } else if (p < 30) {
        b = (uint8_t)((p - 20) * 9); /* 第二跳，略弱 */
    } else if (p < 40) {
        b = (uint8_t)((40 - p) * 8);
    } else {
        b = 4; /* 静默期底光 */
    }
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue + (uint16_t)(i * 3), state.sat, b);
    }
    state.step += state.speed;
}

static void fx_rainbow_wave(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue + (uint32_t)i * HUE_MAX / STRIP_NUM_PIXELS + state.step,
                  state.sat, 100);
    }
    state.step += state.speed * 2;
}

static void fx_rainbow_cycle(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue + state.step, state.sat, 100);
    }
    state.step += state.speed * 3;
}

static void fx_meteor(void) {
    uint32_t head = state.step % (STRIP_NUM_PIXELS + 12);
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        int d = (int)head - i;
        uint8_t b = (d >= 0 && d < 8) ? (uint8_t)(100 - d * 12) : 0;
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed * 2;
}

static void fx_meteor_shower(void) {
    blackout();
    for (int m = 0; m < 4; m++) {
        uint32_t off = fx_rand_at(m, state.step / 6) % STRIP_NUM_PIXELS;
        uint32_t p = (state.step / 2 + off) % (STRIP_NUM_PIXELS + 6);
        for (int t = 0; t < 5; t++) {
            int idx = (int)p - t;
            if (idx >= 0 && idx < STRIP_NUM_PIXELS) {
                uint8_t b = (uint8_t)(100 - t * 20);
                if (b > pixels[idx].b) {
                    set_pixel(idx, state.hue + m * 30, state.sat, b);
                }
            }
        }
    }
    state.step += state.speed;
}

static void fx_breathing_rainbow(void) {
    uint32_t p = state.step % 200;
    uint8_t b = (uint8_t)(p < 100 ? p : 200 - p);
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue + (uint32_t)i * HUE_MAX / STRIP_NUM_PIXELS + state.step / 4,
                  state.sat, b);
    }
    state.step += state.speed;
}

static void fx_wave(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t phase = ((uint32_t)i * 12 + state.step * 2) % 256;
        uint8_t b = (uint8_t)(phase < 128 ? phase * 2 : (255 - phase) * 2);
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed;
}

static void fx_knight(void) {
    uint32_t span = STRIP_NUM_PIXELS * 2;
    uint32_t pos = state.step % span;
    int head = pos < STRIP_NUM_PIXELS ? (int)pos
                                      : (int)(span - pos);
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        int d = abs_i(i - head);
        uint8_t b = d == 0 ? 100 : (d < 4 ? (uint8_t)(100 - d * 25) : 0);
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed * 2;
}

static void fx_cylon(void) {
    uint32_t span = STRIP_NUM_PIXELS * 2;
    uint32_t pos = state.step % span;
    int head = pos < STRIP_NUM_PIXELS ? (int)pos : (int)(span - pos);
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        int d = MIN(abs_i(i - head), abs_i(i - (STRIP_NUM_PIXELS - 1 - head)));
        uint8_t b = d == 0 ? 100 : (d < 3 ? (uint8_t)(100 - d * 30) : 0);
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed * 2;
}

static void fx_strobe(void) {
    bool on = (state.step % 20) < 4;
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, state.hue, state.sat, on ? 100 : 0);
    }
    state.step += state.speed;
}

/* 闪电：暗场里随机点缀，偶尔整条瞬间闪亮并留一层余辉。
 * （替换原 Hyper Strobe：它和 Strobe 只是闪的快慢不同。） */
static void fx_lightning(void) {
    uint32_t r = fx_rand_at(1, state.step / 4) & 0xFF;
    if (r > 235) {
        for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
            set_pixel(i, state.hue, 15, 100); /* 近白主闪 */
        }
    } else if (r > 225) {
        for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
            set_pixel(i, state.hue, 40, 55); /* 余辉 */
        }
    } else {
        blackout();
        for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
            uint8_t q = (uint8_t)(fx_rand_at(i, state.step / 9) & 0x1F);
            if (q > 28) {
                set_pixel(i, state.hue, state.sat, 8);
            }
        }
    }
    state.step += state.speed;
}

static void fx_fire(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint8_t r = (uint8_t)(fx_rand_at(i, state.step / 3) & 0x3F);
        set_pixel(i, 5 + r / 4, 100, (uint8_t)(60 + r));
    }
    state.step += state.speed;
}

static void fx_ice(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint8_t r = (uint8_t)(fx_rand_at(i, state.step / 4) & 0x3F);
        set_pixel(i, 170 + r / 3, 80, (uint8_t)(60 + r));
    }
    state.step += state.speed;
}

static void fx_aurora(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t phase = ((uint32_t)i * 9 + state.step * 2) % 256;
        uint16_t h = 120 + (uint16_t)((phase * 120) / 256) + state.hue / 3;
        uint8_t b = (uint8_t)(30 + (phase < 128 ? phase : 255 - phase));
        set_pixel(i, h, state.sat, b);
    }
    state.step += state.speed;
}

static void fx_plasma(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t p1 = ((uint32_t)i * 7 + state.step * 3) % 256;
        uint32_t p2 = ((uint32_t)i * 13 + state.step * 2) % 256;
        uint16_t h = (uint16_t)(((p1 + p2) * HUE_MAX / 2 / 256) + state.hue) % HUE_MAX;
        uint8_t b = (uint8_t)(35 + ((p1 ^ p2) & 0x3F));
        set_pixel(i, h, state.sat, b);
    }
    state.step += state.speed;
}

static void fx_sparkle(void) {
    blackout();
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint8_t r = (uint8_t)(fx_rand_at(i, state.step) & 0xFF);
        if (r > 244) {
            set_pixel(i, state.hue, state.sat, 100);
        } else if (r > 232) {
            set_pixel(i, state.hue, state.sat, 30);
        }
    }
    state.step += state.speed;
}

static void fx_random_hue(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint16_t h = (uint16_t)(fx_rand_at(i, state.step / 4) % HUE_MAX);
        set_pixel(i, h, state.sat, 100);
    }
    state.step += state.speed;
}

static void fx_lava(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t p = ((uint32_t)i * 11 + state.step * 2) % 256;
        uint16_t h = (uint16_t)((p * 60 / 256) + state.hue / 6) % 60;
        uint8_t b = (uint8_t)(40 + (p < 128 ? p : 255 - p) / 2);
        set_pixel(i, h, 100, b);
    }
    state.step += state.speed;
}

static void fx_ocean(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t p = ((uint32_t)i * 10 + state.step * 2) % 256;
        uint16_t h = 180 + (uint16_t)((p * 40) / 256);
        uint8_t b = (uint8_t)(35 + (p < 128 ? p : 255 - p) / 2);
        set_pixel(i, h, state.sat, b);
    }
    state.step += state.speed;
}

static void fx_pinwheel(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint16_t h = (uint16_t)(((uint32_t)i * HUE_MAX / STRIP_NUM_PIXELS * 3 + state.step * 4) % HUE_MAX);
        set_pixel(i, h, state.sat, 100);
    }
    state.step += state.speed;
}

/* 数字雨：4 组雨滴各自以不同速度滑落，路径不是等距排列，落点由哈希扰动。
 * （替换原 Scanner：它与 Knight 同为单点扫描，只是背景亮一点。） */
static void fx_digital_rain(void) {
    blackout();
    for (int d = 0; d < 4; d++) {
        uint32_t span = STRIP_NUM_PIXELS + 10;
        uint32_t spd = 1 + (uint32_t)d;
        uint32_t pos = (state.step * spd / 2 + (uint32_t)d * span / 4 +
                        fx_rand_at((uint32_t)d, state.step / 50) % 7) %
                       span;
        uint16_t h = state.hue + (uint16_t)(d * 40);
        for (int t = 0; t < 4; t++) {
            int idx = (int)pos - t;
            if (idx >= 0 && idx < STRIP_NUM_PIXELS) {
                set_pixel(idx, h, state.sat, (uint8_t)(95 - t * 22));
            }
        }
    }
    state.step += state.speed;
}

static void fx_christmas(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint16_t h = ((i + state.step / 4) % 2) ? 0 : 120;
        uint8_t r = (uint8_t)(fx_rand_at(i, state.step / 4) & 0x1F);
        set_pixel(i, h, 100, (uint8_t)(70 + r));
    }
    state.step += state.speed;
}

static void fx_color_wipe(void) {
    uint32_t filled = (state.step / 2) % (STRIP_NUM_PIXELS + 1);
    uint16_t h = (uint16_t)(state.hue + state.step / 8);
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        set_pixel(i, h, state.sat, (uint32_t)i < filled ? 100 : 0);
    }
    state.step += state.speed;
}

static void fx_rainbow_spiral(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint16_t h = (uint16_t)(((uint32_t)i * HUE_MAX / STRIP_NUM_PIXELS +
                                state.step * 2 + (uint32_t)i * i / 4) % HUE_MAX);
        set_pixel(i, h, state.sat, 100);
    }
    state.step += state.speed;
}

static void fx_disco(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint8_t r = (uint8_t)(fx_rand_at(i, state.step) & 0xFF);
        if (r > 200) {
            uint16_t h = (uint16_t)(fx_rand_at(i, state.step + 1) % HUE_MAX);
            set_pixel(i, h, 100, 100);
        } else {
            pixels[i] = (struct led_rgb){ 0 };
        }
    }
    state.step += state.speed;
}

/* 对撞：左右两半完全镜像，两个互补色相各自从外侧向中间推移。 */
static void fx_split(void) {
    int half = STRIP_NUM_PIXELS / 2;
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        int idx = i < half ? i : STRIP_NUM_PIXELS - 1 - i;
        uint32_t phase = ((uint32_t)idx * 12 + state.step * 2) % 256;
        uint8_t b = (uint8_t)(phase < 128 ? 30 + phase : 30 + (255 - phase));
        uint16_t h = (i < half) ? state.hue : (uint16_t)(state.hue + 180);
        set_pixel(i, h, state.sat, b);
    }
    state.step += state.speed;
}

/* 锯齿：锐利的三角波单向推进（与 Wave 的柔和正弦形成对比）。 */
static void fx_zigzag(void) {
    const uint32_t period = 12;
    const uint32_t half = period / 2;
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t p = ((uint32_t)i + state.step) % period;
        uint8_t b = p < half ? (uint8_t)(p * 100 / (half - 1))
                             : (uint8_t)((period - p) * 100 / half);
        set_pixel(i, state.hue, state.sat, b);
    }
    state.step += state.speed;
}

/* 链条：每隔固定格数一颗亮点，整串匀速滚动，色相按节递进。 */
static void fx_chain(void) {
    const uint32_t gap = 4;
    uint32_t head = state.step % gap;
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        uint32_t p = ((uint32_t)i + head) % gap;
        uint8_t b = p == 0 ? 100 : 6;
        set_pixel(i, state.hue + (uint16_t)((uint32_t)i / gap * 25), state.sat, b);
    }
    state.step += state.speed;
}

/* 萤火虫：几个光点各自随机漂流，亮度带呼吸感，旁边留一圈微光。 */
static void fx_firefly(void) {
    blackout();
    for (int f = 0; f < 3; f++) {
        uint32_t pos = fx_rand_at((uint32_t)f, state.step / 12 + (uint32_t)f) % STRIP_NUM_PIXELS;
        uint32_t glow = fx_rand_at((uint32_t)f + 7, state.step / 9) & 0x3F;
        if (glow < 12) {
            continue; /* 萤火虫忽明忽暗 */
        }
        uint8_t b = (uint8_t)(40 + glow);
        uint16_t h = state.hue + (uint16_t)(f * 60);
        set_pixel((int)pos, h, state.sat, b);
        if ((int)pos - 1 >= 0) {
            set_pixel((int)pos - 1, h, state.sat, (uint8_t)(b / 4));
        }
        if ((int)pos + 1 < STRIP_NUM_PIXELS) {
            set_pixel((int)pos + 1, h, state.sat, (uint8_t)(b / 4));
        }
    }
    state.step += state.speed;
}

typedef void (*effect_fn)(void);

static const effect_fn effects[ZMK_RGB_EFFECTS_EFFECT_COUNT] = {
    fx_solid,             fx_breathe,        fx_comet,             fx_ripple,
    fx_gradient,          fx_zipper,         fx_twinkle,           fx_heartbeat,
    fx_rainbow_wave,      fx_rainbow_cycle,  fx_meteor,            fx_meteor_shower,
    fx_breathing_rainbow, fx_wave,           fx_knight,            fx_cylon,
    fx_strobe,            fx_lightning,      fx_fire,              fx_ice,
    fx_aurora,            fx_plasma,         fx_sparkle,           fx_random_hue,
    fx_lava,              fx_ocean,          fx_pinwheel,          fx_digital_rain,
    fx_christmas,         fx_color_wipe,     fx_rainbow_spiral,    fx_disco,
    fx_split,             fx_zigzag,         fx_chain,             fx_firefly,
};

/* ---- VCC power switch ---- */

#ifdef RGB_HAVE_VCC
static bool vcc_applied;
#ifdef RGB_VCC_SPEC
static const struct gpio_dt_spec rgb_vcc = RGB_VCC_SPEC;
#endif

static void vcc_set(bool on) {
    if (vcc_applied == on) {
        return;
    }
#ifdef RGB_VCC_SPEC
    if (device_is_ready(rgb_vcc.port)) {
        (void)gpio_pin_set_dt(&rgb_vcc, on ? 1 : 0);
        vcc_applied = on;
        return;
    }
#endif
    /* 兜底：万一板子上真的编进了 ext_power 设备。 */
    const struct device *ext = device_get_binding("ext_power_dev");
    if (ext != NULL && device_is_ready(ext)) {
        if (on) {
            ext_power_enable(ext);
        } else {
            ext_power_disable(ext);
        }
        vcc_applied = on;
        return;
    }
    ARG_UNUSED(on);
}
#else
static void vcc_set(bool on) { ARG_UNUSED(on); }
#endif

/* ---- render loop ---- */

static void apply_brightness(void) {
    for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
        pixels[i].r = (uint8_t)(pixels[i].r * state.brightness / 100);
        pixels[i].g = (uint8_t)(pixels[i].g * state.brightness / 100);
        pixels[i].b = (uint8_t)(pixels[i].b * state.brightness / 100);
    }
}

static void rgb_effects_tick(struct k_work *work) {
    ARG_UNUSED(work);
    if (!(state.on && state.vcc)) {
        return;
    }
    if (state.effect < ZMK_RGB_EFFECTS_EFFECT_COUNT && effects[state.effect]) {
        effects[state.effect]();
    } else {
        fx_solid();
    }
    apply_brightness();
    int err = led_strip ? led_strip_update_rgb(led_strip, pixels, STRIP_NUM_PIXELS) : 0;
    if (err < 0) {
        LOG_ERR("Failed to update RGB strip (%d)", err);
    }
}

K_WORK_DEFINE(rgb_effects_tick_work, rgb_effects_tick);

static void rgb_effects_tick_handler(struct k_timer *timer) {
    if (!(state.on && state.vcc)) {
        return;
    }
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &rgb_effects_tick_work);
}

K_TIMER_DEFINE(rgb_effects_tick_timer, rgb_effects_tick_handler, NULL);

/* ---- split relay (central -> peripheral) ---- */

/* 2.4G（ESB）：ACK payload 上限 48 字节，ZMK 原生 relay 事件约 134 字节装不下，
 * 走 ESB 模块提供的窄带下行（magic + 7 字节）。
 *
 * 这里**不能**在同一个编译单元里放 __weak 兜底定义：GCC 在 -O2 下会把对本地
 * weak 定义的调用直接内联成兜底实现，链接器再也没机会换成 esb_link_central.c
 * 里的强符号 —— 表现就是广播函数一直返回 -ENOTSUP，一个字节都没发出去。
 * 所以改成按 CONFIG_ZMK_SPLIT_ESB 条件 extern：没编 ESB 模块的固件（蓝牙直连）
 * 根本不引用这个符号。 */
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ESB)
extern int esb_link_broadcast_small(uint8_t magic, const uint8_t *data, uint8_t length);
#define RGB_HAVE_ESB_DOWNLINK 1
#endif

#define RGB_ESB_REPLY_MAGIC 0x52
#define RGB_ESB_PAYLOAD_LEN 7

struct zmk_rgb_fx_sync_ev {
    bool on;
    bool vcc;
    uint8_t effect;
    uint8_t brightness;
    uint8_t speed;
    uint16_t hue;
    uint8_t sat;
    uint8_t source;
};

ZMK_EVENT_DECLARE(zmk_rgb_fx_sync_ev);
ZMK_EVENT_IMPL(zmk_rgb_fx_sync_ev);

static void relay_state_to_peripheral(void) {
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    struct zmk_rgb_fx_sync_ev ev = {
        .on = state.on,
        .vcc = state.vcc,
        .effect = state.effect,
        .brightness = state.brightness,
        .speed = state.speed,
        .hue = state.hue,
        .sat = state.sat,
        .source = ZMK_RELAY_EVENT_SOURCE_SELF,
    };
#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
    raise_zmk_rgb_fx_sync_ev(ev);
#endif

    /* ESB 窄带通道：ACK payload 装得下的紧凑状态，覆盖 2.4G 下的两手灯带。 */
#ifdef RGB_HAVE_ESB_DOWNLINK
    uint8_t packed[RGB_ESB_PAYLOAD_LEN] = {
        (uint8_t)((state.on ? 0x01 : 0x00) | (state.vcc ? 0x02 : 0x00)),
        state.effect,
        state.brightness,
        state.speed,
        (uint8_t)(state.hue & 0xFF),
        (uint8_t)(state.hue >> 8),
        state.sat,
    };
    (void)esb_link_broadcast_small(RGB_ESB_REPLY_MAGIC, packed, sizeof(packed));
#endif
#endif
}

/* ---- settings ---- */

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_on, RGB_EFFECTS_SETTINGS_ID, "on",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_BOOL,
                          ZMK_CUSTOM_SETTING_VALUE_BOOL(
                              IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA_ON_START)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_NO_CONSTRAINT);

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_vcc, RGB_EFFECTS_SETTINGS_ID, "vcc",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_BOOL,
                          ZMK_CUSTOM_SETTING_VALUE_BOOL(true),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_NO_CONSTRAINT);

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_effect, RGB_EFFECTS_SETTINGS_ID, "effect",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(CONFIG_ZMK_RGB_EFFECTS_DYA_EFFECT_START),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(0, ZMK_RGB_EFFECTS_EFFECT_COUNT - 1));

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_brightness, RGB_EFFECTS_SETTINGS_ID, "brightness",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(CONFIG_ZMK_RGB_EFFECTS_DYA_BRIGHTNESS_START),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(0, 100));

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_speed, RGB_EFFECTS_SETTINGS_ID, "speed",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(CONFIG_ZMK_RGB_EFFECTS_DYA_SPEED_START),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(1, 10));

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_hue, RGB_EFFECTS_SETTINGS_ID, "hue",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(CONFIG_ZMK_RGB_EFFECTS_DYA_HUE_START),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(0, 359));

ZMK_CUSTOM_SETTING_DEFINE(rgb_setting_sat, RGB_EFFECTS_SETTINGS_ID, "sat",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(CONFIG_ZMK_RGB_EFFECTS_DYA_SAT_START),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(0, 100));

static int32_t read_int(const char *key, int32_t fallback) {
    struct zmk_custom_setting_value value;
    if (zmk_custom_setting_read_by_key(RGB_EFFECTS_SETTINGS_ID, key, &value) != 0 ||
        value.type != ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32) {
        return fallback;
    }
    return value.int32_value;
}

static bool read_bool(const char *key, bool fallback) {
    struct zmk_custom_setting_value value;
    if (zmk_custom_setting_read_by_key(RGB_EFFECTS_SETTINGS_ID, key, &value) != 0 ||
        value.type != ZMK_CUSTOM_SETTING_VALUE_TYPE_BOOL) {
        return fallback;
    }
    return value.bool_value;
}

static int write_int(const char *key, int32_t v) {
    struct zmk_custom_setting_value value = ZMK_CUSTOM_SETTING_VALUE_INT32(v);
    return zmk_custom_setting_write_by_key(RGB_EFFECTS_SETTINGS_ID, key, &value,
                                           ZMK_CUSTOM_SETTING_WRITE_MODE_PERSIST);
}

static int write_bool(const char *key, bool v) {
    struct zmk_custom_setting_value value = ZMK_CUSTOM_SETTING_VALUE_BOOL(v);
    return zmk_custom_setting_write_by_key(RGB_EFFECTS_SETTINGS_ID, key, &value,
                                           ZMK_CUSTOM_SETTING_WRITE_MODE_PERSIST);
}

/* Apply a state to RAM + hardware. `from_relay` suppresses the relay echo. */
static void apply_to_state(const struct zmk_rgb_effects_state *s, bool from_relay) {
    bool effect_changed = (state.effect != s->effect);
    bool was_running = state.on && state.vcc;

    state.on = s->on;
    state.vcc = s->vcc;
    state.effect = s->effect;
    state.brightness = s->brightness;
    state.speed = s->speed;
    state.hue = s->hue;
    state.sat = s->sat;
    if (effect_changed) {
        state.step = 0;
    }

    bool now_running = state.on && state.vcc;
    if (now_running) {
        vcc_set(true);
        if (!was_running && !k_is_in_isr()) {
            k_msleep(2); /* 等 VCC 稳住，第一帧 SPI 才不会丢；ISR 里不允许睡。 */
        }
        k_timer_start(&rgb_effects_tick_timer, K_NO_WAIT, K_MSEC(50));
    } else {
        k_timer_stop(&rgb_effects_tick_timer);
        blackout();
        if (led_strip) {
            led_strip_update_rgb(led_strip, pixels, STRIP_NUM_PIXELS);
        }
        if (!state.vcc) {
            vcc_set(false);
        }
    }

    if (!from_relay && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)) {
        relay_state_to_peripheral();
    }
}

static void apply_settings(bool from_relay) {
    struct zmk_rgb_effects_state s = {
        .on = read_bool("on", IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA_ON_START)),
        .vcc = read_bool("vcc", true),
        .effect = (uint8_t)CLAMP(read_int("effect", CONFIG_ZMK_RGB_EFFECTS_DYA_EFFECT_START), 0,
                                 ZMK_RGB_EFFECTS_EFFECT_COUNT - 1),
        .brightness = (uint8_t)CLAMP(read_int("brightness", CONFIG_ZMK_RGB_EFFECTS_DYA_BRIGHTNESS_START), 0, 100),
        .speed = (uint8_t)CLAMP(read_int("speed", CONFIG_ZMK_RGB_EFFECTS_DYA_SPEED_START), 1, 10),
        .hue = (uint16_t)CLAMP(read_int("hue", CONFIG_ZMK_RGB_EFFECTS_DYA_HUE_START), 0, HUE_MAX - 1),
        .sat = (uint8_t)CLAMP(read_int("sat", CONFIG_ZMK_RGB_EFFECTS_DYA_SAT_START), 0, 100),
    };
    apply_to_state(&s, from_relay);
}

/* ESB 窄带下行的接收端（peripheral）：覆盖 esb_link 里的同名弱符号。
 * 2.4G 下灯效统一由接收器（central）改，再广播到两手。
 *
 * 上下文很重要：这个函数是从 ESB 中断（RX_RECEIVED / TX_SUCCESS）里被调到的。
 * apply_to_state() 会调 led_strip_update_rgb()（SPI 阻塞传输）和 vcc_set()
 * （ext_power 设备操作），在 ISR 里直接执行会卡死 radio 线程 —— 现象就是
 * 「收到一次状态后灯黑掉、再也不受控」。所以这里只登记最新状态，
 * 真正应用交给 system workqueue。 */
static uint8_t esb_pending[RGB_ESB_PAYLOAD_LEN];
static bool esb_pending_valid;

/* 抑制 custom-setting 事件回环（见 rgb_effects_listener）。 */
static bool suppress_setting_listener;

/* 远端来的状态也落 NVS：否则"接收器改的灯效"在两只手上只是临时 RAM 状态，
 * 任一只手重启就回到它自己的旧值。只在真正变化时写，避免每个 128ms 心跳都擦写
 * flash（那会很快耗尽擦写寿命）。 */
static void persist_state_diff(const struct zmk_rgb_effects_state *s) {
    suppress_setting_listener = true;
    if (state.on != s->on) {
        (void)write_bool("on", s->on);
    }
    if (state.vcc != s->vcc) {
        (void)write_bool("vcc", s->vcc);
    }
    if (state.effect != s->effect) {
        (void)write_int("effect", s->effect);
    }
    if (state.brightness != s->brightness) {
        (void)write_int("brightness", s->brightness);
    }
    if (state.speed != s->speed) {
        (void)write_int("speed", s->speed);
    }
    if (state.hue != s->hue) {
        (void)write_int("hue", (int32_t)s->hue);
    }
    if (state.sat != s->sat) {
        (void)write_int("sat", s->sat);
    }
    suppress_setting_listener = false;
}

static void esb_pending_apply(struct k_work *work) {
    ARG_UNUSED(work);
    if (!esb_pending_valid) {
        return;
    }
    esb_pending_valid = false;
    const uint8_t *data = esb_pending;
    struct zmk_rgb_effects_state s = {
        .on = (data[0] & 0x01) != 0,
        .vcc = (data[0] & 0x02) != 0,
        .effect = (uint8_t)CLAMP(data[1], 0, ZMK_RGB_EFFECTS_EFFECT_COUNT - 1),
        .brightness = (uint8_t)CLAMP(data[2], 0, 100),
        .speed = (uint8_t)CLAMP(data[3], 1, 10),
        .hue = (uint16_t)((uint16_t)data[4] | ((uint16_t)data[5] << 8)),
        .sat = (uint8_t)CLAMP(data[6], 0, 100),
    };
    /* 接收器会在 1.5s 窗口内把同一份状态跟着每个 ACK 重发几次（防丢），
     * 这里做去重：状态没变就什么都不做，否则每次重复帧都会重启效果动画。
     * 也避免重复写 NVS。 */
    if (s.on == state.on && s.vcc == state.vcc && s.effect == state.effect &&
        s.brightness == state.brightness && s.speed == state.speed && s.hue == state.hue &&
        s.sat == state.sat) {
        return;
    }
    persist_state_diff(&s);
    apply_to_state(&s, true);
}
K_WORK_DEFINE(esb_pending_work, esb_pending_apply);

void esb_small_reply_rx(uint8_t magic, const uint8_t *data, uint8_t length) {
    if (magic != RGB_ESB_REPLY_MAGIC || length < RGB_ESB_PAYLOAD_LEN) {
        return;
    }
    memcpy(esb_pending, data, RGB_ESB_PAYLOAD_LEN);
    esb_pending_valid = true;
    k_work_submit(&esb_pending_work);
}

/* Relay receive handler (peripheral). */
#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
static int rgb_fx_sync_listener(const zmk_event_t *eh) {
    struct zmk_rgb_fx_sync_ev *ev = as_zmk_rgb_fx_sync_ev(eh);
    if (!ev) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    /* Events relayed from the central arrive with a non-SELF source. */
    if (ev->source == ZMK_RELAY_EVENT_SOURCE_SELF) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    struct zmk_rgb_effects_state s = {
        .on = ev->on,
        .vcc = ev->vcc,
        .effect = (uint8_t)CLAMP(ev->effect, 0, ZMK_RGB_EFFECTS_EFFECT_COUNT - 1),
        .brightness = (uint8_t)CLAMP(ev->brightness, 0, 100),
        .speed = (uint8_t)CLAMP(ev->speed, 1, 10),
        .hue = ev->hue,
        .sat = ev->sat,
    };
    apply_to_state(&s, true);
    return ZMK_EV_EVENT_HANDLED;
}

ZMK_LISTENER(rgb_fx_sync, rgb_fx_sync_listener);
ZMK_SUBSCRIPTION(rgb_fx_sync, zmk_rgb_fx_sync_ev);
#endif

/* Setting changes re-apply locally; only central relays outward. */
static int rgb_effects_listener(const zmk_event_t *eh) {
    /* 把远端（2.4G 窄带 / relay）来的状态写回 NVS 时会 raise 一堆 changed
     * 事件，这里直接吞掉，避免 "写设置 -> 再应用 -> 再广播" 的回环。 */
    if (suppress_setting_listener) {
        return -ENOTSUP;
    }
    const struct zmk_custom_setting_changed *ev = as_zmk_custom_setting_changed(eh);
    if (ev && ev->setting &&
        strcmp(ev->setting->custom_subsystem_id, RGB_EFFECTS_SETTINGS_ID) == 0) {
        apply_settings(false);
        return 0;
    }
    if (as_zmk_custom_settings_initialized(eh)) {
        /* 启动时只恢复本机自己的持久状态，**不向外广播**。
         * 否则接收器（无灯带，状态是它自己的默认值）一上电就把两只手刚读出来的
         * 状态覆盖掉 —— 表现就是"灯效关了，重启又自己亮、效果也回默认"。 */
        apply_settings(true);
        return 0;
    }
    return -ENOTSUP;
}

ZMK_LISTENER(rgb_effects, rgb_effects_listener);
ZMK_SUBSCRIPTION(rgb_effects, zmk_custom_setting_changed);
ZMK_SUBSCRIPTION(rgb_effects, zmk_custom_settings_initialized);

/* ---- relay event plumbing ---- */
#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT) && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
ZMK_RELAY_EVENT_CENTRAL_TO_PERIPHERAL(zmk_rgb_fx_sync_ev, rgb, source);
#endif
#if IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
ZMK_RELAY_EVENT_HANDLE(zmk_rgb_fx_sync_ev, rgb, source);
#endif

/* ---- public API ---- */

/* 空闲/睡眠省电用：只关灯带，不动 state（用户意图）也不写 NVS。
 * 唤醒时 state 还是原样，直接恢复动画，不会出现"关灯后重启变回默认"。 */
void zmk_rgb_effects_blank(bool blank) {
    if (blank) {
        k_timer_stop(&rgb_effects_tick_timer);
        blackout();
        if (led_strip) {
            (void)led_strip_update_rgb(led_strip, pixels, STRIP_NUM_PIXELS);
        }
        return;
    }

    if (state.on && state.vcc) {
        k_timer_start(&rgb_effects_tick_timer, K_NO_WAIT, K_MSEC(50));
    }
}

/* 切灯带供电（硬件），同样不改用户状态。 */
void zmk_rgb_effects_power_save(bool cut_vcc) {
    if (cut_vcc) {
        vcc_set(false);
    } else if (state.on && state.vcc) {
        vcc_set(true);
    }
}

int zmk_rgb_effects_toggle(void) { return write_bool("on", !state.on); }
int zmk_rgb_effects_on(void) { return write_bool("on", true); }
int zmk_rgb_effects_off(void) { return write_bool("on", false); }

/* LOCAL PATCH: 上电时若灯效开关还是关的，顺手把它打开。
 * 否则 ON_START=n（或用户此前按过 TOG 关灯）之后，光按 VCC 键只会给灯带供电，
 * state.on 仍为 false，tick 里 `state.on && state.vcc` 不成立 —— 表现就是
 * 「VCC 通了但灯不亮、所有灯效键都像失灵」。 */
int zmk_rgb_effects_vcc_toggle(void) {
    if (!state.vcc && !state.on) {
        (void)write_bool("on", true);
    }
    return write_bool("vcc", !state.vcc);
}
int zmk_rgb_effects_vcc_on(void) {
    if (!state.on) {
        (void)write_bool("on", true);
    }
    return write_bool("vcc", true);
}
int zmk_rgb_effects_vcc_off(void) { return write_bool("vcc", false); }

int zmk_rgb_effects_select_effect(int effect) {
    if (effect < 0 || effect >= ZMK_RGB_EFFECTS_EFFECT_COUNT) {
        return -EINVAL;
    }
    return write_int("effect", effect);
}

int zmk_rgb_effects_cycle_effect(int direction) {
    int e = (int)state.effect + direction;
    e = (e % ZMK_RGB_EFFECTS_EFFECT_COUNT + ZMK_RGB_EFFECTS_EFFECT_COUNT) %
        ZMK_RGB_EFFECTS_EFFECT_COUNT;
    return write_int("effect", e);
}

int zmk_rgb_effects_change_brightness(int direction) {
    return write_int("brightness", CLAMP((int)state.brightness + direction * 5, 0, 100));
}
int zmk_rgb_effects_change_speed(int direction) {
    return write_int("speed", CLAMP((int)state.speed + direction, 1, 10));
}
int zmk_rgb_effects_change_hue(int direction) {
    int h = ((int)state.hue + direction * 10) % HUE_MAX;
    if (h < 0) h += HUE_MAX;
    return write_int("hue", h);
}
int zmk_rgb_effects_change_sat(int direction) {
    return write_int("sat", CLAMP((int)state.sat + direction * 10, 0, 100));
}

int zmk_rgb_effects_get_state(struct zmk_rgb_effects_state *out) {
    if (!out) return -EINVAL;
    out->on = state.on;
    out->vcc = state.vcc;
    out->effect = state.effect;
    out->brightness = state.brightness;
    out->speed = state.speed;
    out->hue = state.hue;
    out->sat = state.sat;
    return 0;
}

int zmk_rgb_effects_set_state(const struct zmk_rgb_effects_state *in) {
    if (!in) return -EINVAL;
    int rc = 0;
    if (in->on != state.on) rc = write_bool("on", in->on);
    if (rc == 0 && in->vcc != state.vcc) rc = write_bool("vcc", in->vcc);
    if (rc == 0 && in->effect != state.effect) rc = write_int("effect", in->effect);
    if (rc == 0 && in->brightness != state.brightness) rc = write_int("brightness", in->brightness);
    if (rc == 0 && in->speed != state.speed) rc = write_int("speed", in->speed);
    if (rc == 0 && in->hue != state.hue) rc = write_int("hue", in->hue);
    if (rc == 0 && in->sat != state.sat) rc = write_int("sat", in->sat);
    return rc;
}

/* ---- init ---- */

static int rgb_effects_init(void) {
#if !IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA_NO_STRIP)
    led_strip = DEVICE_DT_GET(STRIP_CHOSEN);
    if (!device_is_ready(led_strip)) {
        LOG_ERR("LED strip device not ready");
        return -ENODEV;
    }
#else
    led_strip = NULL;
#endif

#ifdef RGB_VCC_SPEC
    /* 供电脚配不上只降级，绝不让 init 返回错误：SYS_INIT 返回负值在 Zephyr 里
     * 会让启动直接停下，整机按键/轨迹球全部失效。灯可以没有，键盘不能死。 */
    if (!device_is_ready(rgb_vcc.port)) {
        LOG_WRN("RGB VCC GPIO port not ready, 灯带供电不受控");
    } else {
        int ret = gpio_pin_configure_dt(&rgb_vcc, GPIO_OUTPUT_INACTIVE);
        if (ret < 0) {
            LOG_WRN("RGB VCC GPIO config failed (%d), 灯带供电不受控", ret);
        }
    }
    vcc_applied = false;
#endif

    state.on = IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA_ON_START);
    state.vcc = true;
    state.effect = CONFIG_ZMK_RGB_EFFECTS_DYA_EFFECT_START;
    state.brightness = CONFIG_ZMK_RGB_EFFECTS_DYA_BRIGHTNESS_START;
    state.speed = CONFIG_ZMK_RGB_EFFECTS_DYA_SPEED_START;
    state.hue = CONFIG_ZMK_RGB_EFFECTS_DYA_HUE_START;
    state.sat = CONFIG_ZMK_RGB_EFFECTS_DYA_SAT_START;
    state.step = 0;

    return 0;
}

SYS_INIT(rgb_effects_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
