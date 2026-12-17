// SPDX-License-Identifier: MIT
//
// 接收器屏幕息屏（只对带屏的 2.4G dongle 生效）
//
// 为什么不用 ZMK 自带的 CONFIG_ZMK_DISPLAY_BLANK_ON_IDLE
// ------------------------------------------------------
// 那个开关跟随的是 ZMK 的空闲状态（activity_settings.idle_ms），而这个值是
// 存在 NVS 里的运行时设置：DYA 设置页把它改成"从不"之后就是 0，固件里的
// CONFIG_ZMK_IDLE_TIMEOUT 再也管不到它。另外它的默认值只有 30 秒，对一块
// 常显状态的副屏来说太快。
//
// 这里用一个只属于接收器自己的空闲计时器：
//   - 收到任何键位事件（左右手都算）或轨迹球输入就重置计时
//   - 计时到期就把面板 DISPOFF（display_blanking_on），面板变黑
//   - 下一次有输入时 DISPON（display_blanking_off）恢复
// 与 NVS、DYA 设置、ZMK 的空闲/睡眠逻辑完全解耦，改时间只需改 Kconfig。

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/logging/log.h>

#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>

#if IS_ENABLED(CONFIG_ZMK_ESB_SCREEN_IDLE) && DT_HAS_CHOSEN(zmk_display)

LOG_MODULE_REGISTER(esb_screen_idle, CONFIG_ZMK_LOG_LEVEL);

#define SCREEN_IDLE_MS CONFIG_ZMK_ESB_SCREEN_IDLE_MS

static const struct device *const screen_dev = DEVICE_DT_GET(DT_CHOSEN(zmk_display));

/* 背光控制在 custom_status_screen.c 里。弱引用：不带那块屏的固件不会有这个
 * 符号，调用前判空即可（不会因此链接失败）。 */
extern void prospector_screen_blank(bool blank) __attribute__((weak));

static bool blanked;
static struct k_work_delayable idle_work;
static struct k_work wake_work;

static void arm_timer(void) {
#if SCREEN_IDLE_MS > 0
    k_work_reschedule(&idle_work, K_MSEC(SCREEN_IDLE_MS));
#endif
}

static void idle_work_handler(struct k_work *work) {
    if (blanked) {
        return;
    }
    if (!device_is_ready(screen_dev)) {
        return;
    }

    /* 先 DISPOFF（面板停止显示），再把背光拉到最暗。
     * 只做 DISPOFF 时，有些 ST7789 面板会留残影/白底 —— 看起来"没黑"。 */
    int rc = display_blanking_on(screen_dev);
    if (rc < 0) {
        LOG_WRN("Failed to blank display (%d)", rc);
    }
    if (prospector_screen_blank) {
        prospector_screen_blank(true);
    }

    blanked = true;
    LOG_INF("Screen off after %d ms idle", SCREEN_IDLE_MS);
}

static void wake_work_handler(struct k_work *work) {
    if (!blanked) {
        return;
    }
    /* 顺序：先上背光再 DISPON，避免"已点亮但面板还是关着"的一帧黑。 */
    if (prospector_screen_blank) {
        prospector_screen_blank(false);
    }
    if (display_blanking_off(screen_dev) < 0) {
        return;
    }
    blanked = false;
    LOG_INF("Screen on");
}

/* 任何输入都算“有人在用”：先把屏幕点亮，再重置计时。 */
static void note_input(void) {
    if (blanked) {
        k_work_submit(&wake_work);
    }
    arm_timer();
}

static int screen_idle_event_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    /* 只认按下：松开不额外刷新计时，省掉一半唤醒次数。 */
    if (ev != NULL && ev->state) {
        note_input();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(esb_screen_idle, screen_idle_event_listener);
ZMK_SUBSCRIPTION(esb_screen_idle, zmk_position_state_changed);

#if IS_ENABLED(CONFIG_INPUT)
#include <zephyr/input/input.h>

/* 轨迹球：COME 事件在分体中央侧不会走 position 事件，单独接一层。 */
static void screen_idle_input_cb(struct input_event *ev, void *user_data) {
    ARG_UNUSED(ev);
    ARG_UNUSED(user_data);
    k_work_submit(&wake_work);
    arm_timer();
}

INPUT_CALLBACK_DEFINE(NULL, screen_idle_input_cb, NULL);
#endif /* IS_ENABLED(CONFIG_INPUT) */

static int screen_idle_init(void) {
    k_work_init_delayable(&idle_work, idle_work_handler);
    k_work_init(&wake_work, wake_work_handler);
    arm_timer();
    return 0;
}

SYS_INIT(screen_idle_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* CONFIG_ZMK_ESB_SCREEN_IDLE && chosen zmk,display */
