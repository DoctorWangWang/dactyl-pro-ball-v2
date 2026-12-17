/* SPDX-License-Identifier: MIT
 * 矩阵级双键切换：两个实体键分别切到蓝牙直连(slot A) / 2.4G(slot B)。
 * 挂在 physical_layouts.c 的 kscan 事件路径上，不依赖 keymap、层、DYA 或无线连接，
 * 所以 central（slot A）和 peripheral（slot B）两个槽位都能用。
 */
#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log.h>
#include <zmk/keymap.h>

#include "policy.h"

LOG_MODULE_REGISTER(charybdis_dual, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(FIXED_PARTITION_OFFSET(charybdis_dual_mode) == CHARYBDIS_MODE_JOURNAL);
BUILD_ASSERT(FIXED_PARTITION_OFFSET(code_partition) ==
             (CONFIG_CHARYBDIS_DUAL_SLOT ? CHARYBDIS_SLOT_B_START : CHARYBDIS_SLOT_A_START));
BUILD_ASSERT(FIXED_PARTITION_SIZE(charybdis_dual_mode) == CHARYBDIS_PAGE_SIZE);
BUILD_ASSERT(FIXED_PARTITION_SIZE(storage_partition) == 0x8000);
/* A/B 槽共享 NVS_A：蓝牙/有线下改的键位（keymap/l、ksync/*）等设置在 2.4G
 * 槽里直接可见，再由 keymap-sync 模块对账给接收器。 */
BUILD_ASSERT(FIXED_PARTITION_OFFSET(storage_partition) == CHARYBDIS_SLOT_A_NVS);

static int action;
static int last_error;

static bool image_ready(unsigned mode) {
    const struct charybdis_image_table *t = (const void *)CHARYBDIS_SELECTOR_META;
    if (t->magic != CHARYBDIS_META_MAGIC || t->version != 1 || t->count != 2) return false;
    const struct charybdis_image_descriptor *d = &t->image[mode];
    uint32_t base = mode ? CHARYBDIS_SLOT_B_START : CHARYBDIS_SLOT_A_START;
    uint32_t end = mode ? CHARYBDIS_SLOT_B_LIMIT : CHARYBDIS_SLOT_A_LIMIT;
    if (d->mode != mode || d->base != base || d->length < 8 || d->length > end - base) return false;
    const uint32_t *v = (const void *)base;
    return charybdis_vector_valid(v[0], v[1], base, base + d->length) &&
           charybdis_crc32((const void *)base, d->length) == d->crc;
}

static int store_mode(unsigned mode) {
    const struct device *flash = FIXED_PARTITION_DEVICE(charybdis_dual_mode);
    if (!device_is_ready(flash)) return -ENODEV;
    uint32_t record[2] = {CHARYBDIS_MODE_MAGIC | mode, ~(CHARYBDIS_MODE_MAGIC | mode)};
    uint32_t old[2];
    off_t at;
    for (at = CHARYBDIS_MODE_JOURNAL; at < CHARYBDIS_MODE_JOURNAL + CHARYBDIS_PAGE_SIZE; at += 8) {
        int err = flash_read(flash, at, old, sizeof(old));
        if (err) return err;
        if (old[0] == UINT32_MAX && old[1] == UINT32_MAX) break;
    }
    if (at == CHARYBDIS_MODE_JOURNAL + CHARYBDIS_PAGE_SIZE) {
        int err = flash_erase(flash, CHARYBDIS_MODE_JOURNAL, CHARYBDIS_PAGE_SIZE);
        if (err) return err;
        at = CHARYBDIS_MODE_JOURNAL;
    }
    int err = flash_write(flash, at, record, sizeof(record));
    if (err) return err;
    err = flash_read(flash, at, old, sizeof(old));
    return err ? err : memcmp(old, record, sizeof(old)) ? -EIO : 0;
}

static void perform_action(struct k_work *work) {
    ARG_UNUSED(work);
    unsigned target = action;
    if (target == (unsigned)CONFIG_CHARYBDIS_DUAL_SLOT) {
        LOG_INF("Already in slot %c", target ? 'B' : 'A');
        return;
    }
    int err = image_ready(target) ? store_mode(target) : -ENOEXEC;
    last_error = err;
    if (err) {
        LOG_ERR("Mode switch to slot %c failed: %d", target ? 'B' : 'A', err);
        return;
    }
    LOG_INF("Switching to slot %c, rebooting", target ? 'B' : 'A');
    /* Flush folded keymap-sync metadata so a just-saved edit is visible to the
     * other slot / dongle before the radio/reboot cuts power. Only the right
     * half (and images with the sync module enabled) own that metadata; the
     * left peripheral does not compile keymap.c, so calling it there would be
     * an unresolved weak hook. */
#if defined(CONFIG_ZMK_KEYMAP_SYNC_DYA)
    zmk_keymap_sync_flush_now();
#endif
    sys_reboot(SYS_REBOOT_COLD);
}
K_WORK_DELAYABLE_DEFINE(action_work, perform_action);

static void schedule_action(int target) {
    action = target;
    k_work_reschedule(&action_work, K_MSEC(50));
}

/* 双键组合切换：两组键各自"同时按住"满 HOLD_MS 才切换镜像。
 * 任一键单独按下/短按照常输出到 keymap，不会产生延迟。
 *
 * 槽位编号：0 = BLE 组（切 slot A），1 = 2.4G 组（切 slot B）。
 * 每组两个物理键，事件仍然立即 replay，触发器只在两个键同时按下时武装。 */
extern void zmk_physical_layouts_replay_event(uint32_t row, uint32_t column, bool pressed);

struct chord_key {
    uint32_t row;
    uint32_t col;
};

/* [组][A/B] */
static const struct chord_key chord_keys[2][2] = {
    {{CONFIG_CHARYBDIS_DUAL_BLE_KEY_A_ROW, CONFIG_CHARYBDIS_DUAL_BLE_KEY_A_COL},
     {CONFIG_CHARYBDIS_DUAL_BLE_KEY_B_ROW, CONFIG_CHARYBDIS_DUAL_BLE_KEY_B_COL}},
    {{CONFIG_CHARYBDIS_DUAL_2G_KEY_A_ROW, CONFIG_CHARYBDIS_DUAL_2G_KEY_A_COL},
     {CONFIG_CHARYBDIS_DUAL_2G_KEY_B_ROW, CONFIG_CHARYBDIS_DUAL_2G_KEY_B_COL}},
};

static bool key_down[2][2];
static int armed_group = -1; /* -1 = 未武装；0/1 = 该组两键同时按住 */

static bool group_down(int g) { return key_down[g][0] && key_down[g][1]; }

static void hold_expired(struct k_work *work) {
    ARG_UNUSED(work);
    int g = armed_group;
    if (g < 0 || !group_down(g)) {
        return;
    }
    /* 先把两个组合键收尾，避免重启前留下粘键 */
    for (int i = 0; i < 2; i++) {
        if (key_down[g][i]) {
            zmk_physical_layouts_replay_event(chord_keys[g][i].row, chord_keys[g][i].col, false);
            key_down[g][i] = false;
        }
    }
    armed_group = -1;
    schedule_action(g);
}
K_WORK_DELAYABLE_DEFINE(hold_work, hold_expired);

bool charybdis_dual_matrix_event(uint32_t row, uint32_t col, bool pressed) {
    int slot = -1;
    int group = -1;
    for (int g = 0; g < 2 && slot < 0; g++) {
        for (int i = 0; i < 2; i++) {
            if (row == chord_keys[g][i].row && col == chord_keys[g][i].col) {
                slot = i;
                group = g;
                break;
            }
        }
    }
    if (slot < 0) {
        return false;
    }

    /* 事件照常放行：单键短按、以及组合键只按了一个时，行为不变。 */
    zmk_physical_layouts_replay_event(row, col, pressed);
    key_down[group][slot] = pressed;

    if (group_down(group)) {
        armed_group = group;
        k_work_reschedule(&hold_work, K_MSEC(CONFIG_CHARYBDIS_DUAL_HOLD_MS));
    } else if (armed_group == group) {
        /* 组合被拆开，撤销本次切换 */
        armed_group = -1;
        k_work_cancel_delayable(&hold_work);
    }
    return true;
}
