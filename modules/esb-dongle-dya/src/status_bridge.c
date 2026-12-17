// SPDX-License-Identifier: MIT
//
// 接收器（ESB central）-> 屏幕状态桥接
//
// 屏幕那套接口（prospector 显示模块）原本只吃 BLE 分体的数据：
//   ble_battery_update(left, right)  左右手电量，0 = 未连接/未知
//   ble_signal_update(rssi, rate)    信号强度
// 而 BLE 分体在 ESB 模式下整体不编译，所以电量一直是 0（屏幕显示 "--"），
// 连接标记（有电量=已连接）也永远是 ×，信号栏停在 "--dBm"。
//
// ESB 侧其实什么都有：
//   zmk_split_esb_peripheral_changed{source=pipe, connected}
//       —— central.c 的 staleness tick 每秒检查一次，掉线/恢复都会抛事件
//   zmk_peripheral_battery_state_changed{source, state_of_charge}
//       —— 从机 keepalive 包里带的电量，central.c 的 reconcile_battery 抛出
//   esb_link_last_rssi(pipe)
//       —— radio ISR 里读到的 nrf_radio_rssi_sample_get()
// 本文件只做搬运：事件 -> 缓存 -> 显示接口。
//
// pipe 编号由 devicetree 决定：left = pipe 0，right = pipe 1。

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>

#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/split_esb_peripheral_changed.h>

#include "esb_link.h"

LOG_MODULE_REGISTER(esb_status_bridge, CONFIG_ZMK_LOG_LEVEL);

/* 由 prospector 显示模块提供（modules/prospector-zmk-module/boards/shields/src） */
extern void ble_battery_update(uint8_t left, uint8_t right);
extern void ble_signal_update(int8_t rssi, int32_t rate_x100);

#define BRIDGE_LEFT 0
#define BRIDGE_RIGHT 1
#define BRIDGE_SIDES 2

/* 0 = 未连接 / 未知。屏幕据此显示 × 和 "--"。 */
static uint8_t side_level[BRIDGE_SIDES];
/* 最后已知电量：掉线时**不清**，恢复时先回填，避免"重新连上但一直显示未连接"。
 * 之前只有 side_level，掉线置 0 后，central 的 reconcile_battery 只在电量变化时
 * 才抛事件，于是电平没变就永远回不来 —— 屏上一直是 ×。 */
static uint8_t side_last[BRIDGE_SIDES];

static void push_battery(void) { ble_battery_update(side_level[BRIDGE_LEFT], side_level[BRIDGE_RIGHT]); }

static int bridge_listener(const zmk_event_t *eh) {
    const struct zmk_split_esb_peripheral_changed *peer = as_zmk_split_esb_peripheral_changed(eh);
    if (peer != NULL) {
        if (peer->source >= BRIDGE_SIDES) {
            return ZMK_EV_EVENT_BUBBLE;
        }
        if (!peer->connected) {
            side_level[peer->source] = 0;
            push_battery();
            LOG_INF("pipe %u lost", (unsigned)peer->source);
        } else {
            /* 恢复：先用最后已知电量点亮连接标记；真实值随后由电量事件覆盖。 */
            side_level[peer->source] = side_last[peer->source];
            push_battery();
            LOG_INF("pipe %u back (cached %u%%)", (unsigned)peer->source,
                    (unsigned)side_last[peer->source]);
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_peripheral_battery_state_changed *bat =
        as_zmk_peripheral_battery_state_changed(eh);
    if (bat != NULL && bat->source < BRIDGE_SIDES && bat->state_of_charge > 0 &&
        bat->state_of_charge <= 100) {
        side_last[bat->source] = bat->state_of_charge;
        if (side_level[bat->source] != bat->state_of_charge) {
            side_level[bat->source] = bat->state_of_charge;
            push_battery();
            LOG_INF("pipe %u battery %u%%", (unsigned)bat->source,
                    (unsigned)bat->state_of_charge);
        }
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(esb_status_bridge, bridge_listener);
ZMK_SUBSCRIPTION(esb_status_bridge, zmk_split_esb_peripheral_changed);
ZMK_SUBSCRIPTION(esb_status_bridge, zmk_peripheral_battery_state_changed);

/* 信号栏：两条链路里较强的那条，变化才推给显示层（避免每秒重绘）。 */
static void rssi_timer_fn(struct k_timer *timer) {
    ARG_UNUSED(timer);

    int8_t best = esb_link_no_rssi;
    for (uint8_t side = 0; side < BRIDGE_SIDES; side++) {
        int8_t rssi = esb_link_last_rssi(side);
        if (rssi != esb_link_no_rssi && (best == esb_link_no_rssi || rssi > best)) {
            best = rssi;
        }
    }

    static int8_t pushed = esb_link_no_rssi;
    if (best != esb_link_no_rssi && best != pushed) {
        pushed = best;
        ble_signal_update(best, 0);
    }
}

K_TIMER_DEFINE(rssi_timer, rssi_timer_fn, NULL);

static int status_bridge_init(void) {
    k_timer_start(&rssi_timer, K_SECONDS(1), K_SECONDS(1));
    return 0;
}

SYS_INIT(status_bridge_init, APPLICATION, 91);
