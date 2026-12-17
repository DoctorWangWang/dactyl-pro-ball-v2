// SPDX-License-Identifier: MIT
//
// 深度空闲（不断电）——解决"唤醒吞首键"
//
// ZMK 原生的睡眠动作是：挂起所有设备 -> sys_poweroff()。从 System OFF 醒来
// 等于一次复位，芯片要重新跑 boot banner、初始化 BLE/ESB、恢复配对，这段
// 时间里按下的键根本没人采样，于是表现成"第一下没反应、第二下才出字"。
// 矩阵键盘还无法通过 GPIOTE latch 反推出具体是哪一个键（latch 只知道列，
// 不知道行），所以"回放唤醒键"这条路走不通。
//
// 这里改成：进入 IDLE / SLEEP 时只做两件事——
//   1. RGB 灯带软件关 + VCC 断电（32 颗 WS2812 即使全黑，只要还供着电就要
//      吃 20~30 mA，是待机电流的绝对大头）
//   2. 不挂起设备、不断电（射频由 ESB 模块单独管理）
//
// 代价：待机电流高于真断电（nRF52840 常开约数百 µA 量级）。要换回断电，
// 把 CONFIG_ZMK_DEEP_IDLE_DYA 设为 n 即可。

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>

#include <zmk/activity.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>

#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
#include <zmk/usb.h>
#endif

#if IS_ENABLED(CONFIG_ZMK_RGB_EFFECTS_DYA)
#include <zmk/rgb_effects.h>
#endif

#if IS_ENABLED(CONFIG_ZMK_CUSTOM_SETTINGS)
#include <cormoran/zmk/custom_settings.h>
#endif

LOG_MODULE_REGISTER(deep_idle_dya, CONFIG_ZMK_LOG_LEVEL);

/* 灯效与 VCC 策略在编译期固定：IDLE / SLEEP 一律灭灯 + 断灯带 VCC。
 * 原先的 charybdis_power 子系统与 led_mode 自定义设置已移除 —— DYA 里不再出现
 * 那张"没有可用的网页界面"的空卡片，也不再依赖 NVS 覆盖。 */
static bool keep_lights_on(void) { return false; }

/* ---- 视觉状态 ----------------------------------------------------------- */

/* 视觉状态开关（只影响灯带，不动持久化的用户设置）：
 *   IDLE   -> 关灯带 + 断 VCC（灯已经黑了，继续供电只烧 20~30 mA）
 *   SLEEP  -> 同上（deep-idle 不断电，两者视觉一致）
 *   ACTIVE -> 按用户原设置恢复
 * 这三步都不写 NVS，所以"用户把灯关了 -> 休眠 -> 唤醒/重启"仍然是关的。 */
static bool visual_blanked;
static bool vcc_cut;

static void apply_visual(bool blank, bool cut_vcc) {
    /* 关：先黑屏再断电；开：先上电再出画面（否则第一帧打不出来）。 */
    if (blank && !visual_blanked) {
        zmk_rgb_effects_blank(true);
        visual_blanked = true;
    }
    if (cut_vcc != vcc_cut) {
        zmk_rgb_effects_power_save(cut_vcc);
        vcc_cut = cut_vcc;
    }
    if (!blank && visual_blanked) {
        zmk_rgb_effects_blank(false);
        visual_blanked = false;
    }
}

/* 强符号覆盖 activity.c 里的弱定义：不挂起设备、不断电。 */
void zmk_activity_enter_deep_sleep(void) { LOG_INF("deep idle: stay powered, no poweroff"); }

static int deep_idle_listener(const zmk_event_t *eh) {
    const struct zmk_activity_state_changed *ev = as_zmk_activity_state_changed(eh);
    if (ev == NULL) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    /* 常亮模式：什么都不动，灯按用户当前设置在跑。 */
    if (keep_lights_on()) {
        apply_visual(false, false);
        return ZMK_EV_EVENT_BUBBLE;
    }

    switch (ev->state) {
    case ZMK_ACTIVITY_SLEEP:
    case ZMK_ACTIVITY_IDLE:
        /* 按用户要求：IDLE（5 min 不动）/ SLEEP 都灭灯并断 VCC。
         * WS2812 全黑仍要 20~30 mA 待机电流，只有切断供电才是真省电。
         * 顺序由 apply_visual() 保证：先写全黑帧拉低 DIN，再断 VCC。 */
        apply_visual(true, true);
        break;
    default: /* ACTIVE */
        apply_visual(false, false);
        break;
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(deep_idle_dya, deep_idle_listener);
ZMK_SUBSCRIPTION(deep_idle_dya, zmk_activity_state_changed);

/* 休眠时间存在 NVS（activity/s）里，会被旧固件或 DYA 改成 0（=从不休眠）或
 * 一个很大的值，从而让 CONFIG_ZMK_IDLE_SLEEP_TIMEOUT 完全失效 —— 现象就是
 * "键盘永远不休眠、灯也不关"。开机 3 秒（settings 早已加载完）检查一次，
 * 只纠正不合理的值，用户改小（例如 60 秒）仍然尊重。 */
static void activity_fix_handler(struct k_work *work) {
    ARG_UNUSED(work);

    uint32_t sleep_ms = zmk_activity_get_sleep_ms();
    if (sleep_ms == 0 || sleep_ms > CONFIG_ZMK_IDLE_SLEEP_TIMEOUT) {
        LOG_WRN("sleep timeout %u ms is unusable, forcing %d", sleep_ms,
                CONFIG_ZMK_IDLE_SLEEP_TIMEOUT);
        zmk_activity_set_sleep_ms(CONFIG_ZMK_IDLE_SLEEP_TIMEOUT);
    }

    uint32_t idle_ms = zmk_activity_get_idle_ms();
    if (idle_ms == 0 || idle_ms > CONFIG_ZMK_IDLE_TIMEOUT) {
        LOG_WRN("idle timeout %u ms is unusable, forcing %d", idle_ms,
                CONFIG_ZMK_IDLE_TIMEOUT);
        zmk_activity_set_idle_ms(CONFIG_ZMK_IDLE_TIMEOUT);
    }
}

K_WORK_DELAYABLE_DEFINE(activity_fix_work, activity_fix_handler);

static int deep_idle_init(void) {
    k_work_schedule(&activity_fix_work, K_SECONDS(3));
    return 0;
}

SYS_INIT(deep_idle_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
