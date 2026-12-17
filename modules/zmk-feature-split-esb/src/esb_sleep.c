// Copyright 2026 Roman Kuzmitskii (@damex)
// SPDX-License-Identifier: MIT

#include <zephyr/kernel.h>
#include <zmk/activity.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zephyr/logging/log.h>

#include "esb_link.h"
LOG_MODULE_DECLARE(zmk_split_esb, CONFIG_ZMK_SPLIT_ESB_LOG_LEVEL);

/* 射频跟着活动状态走。
 *
 * 历史：最早只处理"停"，没人处理"开"，进过 SLEEP 后射频永久停着，看起来像
 * "叫不醒"。后来补上了 IDLE/ACTIVE 重开，但"停 -> 重开"本身有两个副作用：
 *   1) 接收器 3 秒收不到包就把这一半判成离线，屏上显示 ×；
 *      重连后 central 又因为"电量只在变化时上报"不肯重发，于是一直显示未连接；
 *   2) 重开要重新对齐跳频，轨迹球滚动到指针真的动要等几百毫秒。
 * 现在固件是 deep-idle（SLEEP 状态不断电、不挂起设备），"poweroff 前不能有
 * 进行中的发射"这个约束不存在了，所以 SLEEP 期间保持射频开着：唤醒零延迟，
 * 心跳也一直带着电量，接收器的连接/电量标记不会再假掉线。
 * 待机代价很小（每 128ms 一包，平均几十 µA）。
 * 若关闭 CONFIG_ZMK_DEEP_IDLE_DYA（回到真断电），自动退回原来的"睡眠停射频"。 */
static int esb_sleep_listener(const zmk_event_t *eh) {
    const struct zmk_activity_state_changed *ev = as_zmk_activity_state_changed(eh);
    if (ev == NULL) {
        return 0;
    }

    if (ev->state == ZMK_ACTIVITY_SLEEP) {
#if IS_ENABLED(CONFIG_ZMK_DEEP_IDLE_DYA)
        LOG_INF("ESB: sleep, keep radio on (deep idle)");
#else
        LOG_INF("ESB: going to disable radio");
        (void)esb_link_set_enabled(false);
#endif
    } else {
        LOG_INF("ESB: activity %d, (re)enable radio", (int)ev->state);
        (void)esb_link_set_enabled(true);
    }
    return 0;
}

ZMK_LISTENER(esb_sleep, esb_sleep_listener);
ZMK_SUBSCRIPTION(esb_sleep, zmk_activity_state_changed);
