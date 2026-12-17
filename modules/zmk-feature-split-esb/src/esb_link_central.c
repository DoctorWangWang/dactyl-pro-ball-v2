// Copyright 2026 Roman Kuzmitskii (@damex)
// SPDX-License-Identifier: MIT

/*
 * Central half of the ESB radio layer: source ids and the ACK reverse channel.
 */
#define DT_DRV_COMPAT zmk_split_esb

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/util.h>

#include <esb.h>

#include "esb_link.h"
#include "esb_link_internal.h"

#include <zephyr/logging/log.h>
#define ESB_PERIPHERALS DT_INST_CHILD(0, peripherals)
LOG_MODULE_DECLARE(zmk_split_esb, CONFIG_ZMK_SPLIT_ESB_LOG_LEVEL);

/* Per pipe, not shared: saturated ACK FIFO (powered-off peripheral) stalls only
 * its own queue, never head-of-line blocking the others. */
#define REPLY_QUEUE_DEFINE(node)                                                                    \
    static struct k_msgq reply_queue_##node;                                                       \
    static char reply_buffer_##node[DT_PROP(node, reply_queue_depth) *                              \
                                    sizeof(struct esb_link_packet)] __aligned(4);
DT_FOREACH_CHILD_STATUS_OKAY(ESB_PERIPHERALS, REPLY_QUEUE_DEFINE)

#define REPLY_QUEUE_PTR(node) [DT_PROP(node, pipe)] = &reply_queue_##node,
static struct k_msgq *const reply_queue[] = {
    DT_FOREACH_CHILD_STATUS_OKAY(ESB_PERIPHERALS, REPLY_QUEUE_PTR)
};
#define REPLY_PIPE_COUNT ARRAY_SIZE(reply_queue)

#define REPLY_QUEUE_INIT(node)                                                                      \
    k_msgq_init(&reply_queue_##node, reply_buffer_##node, sizeof(struct esb_link_packet),           \
                DT_PROP(node, reply_queue_depth));
static int reply_queue_init(void) {
    DT_FOREACH_CHILD_STATUS_OKAY(ESB_PERIPHERALS, REPLY_QUEUE_INIT)
    return 0;
}
SYS_INIT(reply_queue_init, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT);

/* Assumes peripheral pipes are contiguous from 0. */
uint8_t esb_link_source_ids(uint8_t *out_ids) {
    __ASSERT_NO_MSG(out_ids != NULL);
    for (uint8_t pipe = 0; pipe < esb_link_pipe_count; pipe++) {
        out_ids[pipe] = pipe;
    }
    return esb_link_pipe_count;
}

/* 窄带下行：一个 magic + 至多 11 字节状态，塞进每个 peripheral 的下一次 ACK。
 * 返回 0 表示所有可达 peripheral 都排上了；部分失败返回最后一次错误。 */
/* 窄带下行：一个 magic + 至多 11 字节状态，塞进每个 peripheral 的下一次 ACK。
 *
 * 为什么不走 reply_queue：那条队列会被电量 / 心跳等其它回复共用，drain 时只保留
 * 「最新一包」，灯效状态很容易被后到的其它回复覆盖掉 —— 表现就是某只手永远收不到。
 * 这里单独存一份待下发状态，并复用它直到 CONFIG 窗口结束。
 *
 * 为什么不一直重发：ACK FIFO 深度有限（16），每 128ms 都给两个 pipe 写一条会很快
 * 灌满并触发整体 flush，把别的回复一起清掉。用 inflight 标志保证每个 pipe 在
 * FIFO 里至多只有一条，该 pipe 一旦上行（esb_link_note_pipe_rx），再补一条。 */
#define SMALL_SETTLE_MS 1500
static uint8_t small_buf[REPLY_PIPE_COUNT][ESB_SMALL_REPLY_MAX];
static uint8_t small_len[REPLY_PIPE_COUNT];
static bool small_has[REPLY_PIPE_COUNT];
static bool small_inflight[REPLY_PIPE_COUNT];
static int64_t small_until;

void esb_link_note_pipe_rx(uint8_t pipe) {
    if (pipe < REPLY_PIPE_COUNT) {
        small_inflight[pipe] = false;
    }
}

int esb_link_broadcast_small(uint8_t magic, const uint8_t *data, uint8_t length) {
    uint8_t buf[ESB_SMALL_REPLY_MAX];
    if (length + 1u > sizeof(buf)) {
        return -EMSGSIZE;
    }
    buf[0] = magic;
    if (length) {
        memcpy(&buf[1], data, length);
    }

    uint8_t ids[8];
    uint8_t count = esb_link_source_ids(ids);
    if (count == 0) {
        return -ENOTCONN;
    }
    for (uint8_t i = 0; i < count; i++) {
        if (ids[i] >= REPLY_PIPE_COUNT) {
            continue;
        }
        memcpy(small_buf[ids[i]], buf, length + 1u);
        small_len[ids[i]] = (uint8_t)(length + 1u);
        small_has[ids[i]] = true;
        /* 有新内容：强制重发，即使 FIFO 里还有一条旧的同 pipe 待取。 */
        small_inflight[ids[i]] = false;
    }
    small_until = k_uptime_get() + SMALL_SETTLE_MS;
    return 0;
}

int esb_link_stage_reply(uint8_t pipe, const uint8_t *data, size_t length) {
    //  LOG_INF("3333 Staging reply to pipe %u:", pipe);
    if (pipe >= REPLY_PIPE_COUNT) {
        return -EINVAL;
    }
    if (length > CONFIG_ZMK_SPLIT_ESB_MAX_PAYLOAD) {
        return -EMSGSIZE;
    }

    if (length == 33) {
        LOG_DBG("esb_link_stage_reply len=33");
    }

    struct esb_link_packet packet = {0};
    packet.pipe = pipe;
    packet.length = (uint8_t)length;
    if (length > 0) {
        memcpy(packet.data, data, length);
    }
    // LOG_INF("4444 Staging reply to pipe %u:", pipe);

    if (k_msgq_put(reply_queue[pipe], &packet, K_NO_WAIT) != 0) {
        // LOG_ERR("3333 Failed to stage reply to pipe %u", pipe);
        return -ENOBUFS;
    }
    return 0;
}

int esb_link_role_start(void) {
    int err = esb_start_rx();
    LOG_INF("ESB CENTRAL RX START: err=%d", err);
    return err;
}

/* ISR-only, so esb_write_payload has a single caller context, no lock. */
static int try_queue(uint8_t pipe, const uint8_t *data, uint8_t length) {
    struct esb_payload payload = {0};
    payload.pipe = pipe;
    payload.length = length;
    if (length > 0) {
        memcpy(payload.data, data, MIN(length, (size_t)CONFIG_ESB_MAX_PAYLOAD_LENGTH));
    }
    return esb_write_payload(&payload);
}

/* 一次 RX-done 里：
 *  1) 每个 pipe 的回复队列只留最新一包（积压的旧状态直接丢）；
 *  2) 窄带状态：只给「FIFO 里当前没有待取条目」的 pipe 补一条；
 *  3) 任何情况都不在循环中间 flush —— 那会把前一个 pipe 刚写好的 ACK 一起清掉，
 *     结果永远只有最后处理的那个 pipe 能收到（左手灯效完全不受控就是这个）。 */
void esb_link_role_rx_done(void) {
    struct esb_link_packet batch[REPLY_PIPE_COUNT];
    size_t count = 0;

    for (uint8_t pipe = 0; pipe < REPLY_PIPE_COUNT && count < ARRAY_SIZE(batch); pipe++) {
        struct esb_link_packet packet;
        struct esb_link_packet latest = {0};
        bool has_latest = false;
        while (k_msgq_get(reply_queue[pipe], &packet, K_NO_WAIT) == 0) {
            latest = packet;
            has_latest = true;
        }
        if (has_latest) {
            batch[count++] = latest;
        }
    }

    bool small_active = (k_uptime_get() < small_until);
    size_t want = count, ok = 0;

    if (count == 0 && !small_active) {
        return;
    }

    for (size_t i = 0; i < count; i++) {
        if (try_queue(batch[i].pipe, batch[i].data, batch[i].length) == 0) {
            ok++;
        }
    }

    if (small_active) {
        for (uint8_t pipe = 0; pipe < REPLY_PIPE_COUNT; pipe++) {
            if (!small_has[pipe] || small_inflight[pipe]) {
                continue;
            }
            want++;
            if (try_queue(pipe, small_buf[pipe], small_len[pipe]) == 0) {
                ok++;
                small_inflight[pipe] = true;
            }
        }
    }

    if (ok < want) {
        /* FIFO 满（某只手长时间没取走旧 ACK）：整清一次再全量重写。 */
        esb_flush_tx();
        for (size_t i = 0; i < count; i++) {
            (void)try_queue(batch[i].pipe, batch[i].data, batch[i].length);
        }
        if (small_active) {
            for (uint8_t pipe = 0; pipe < REPLY_PIPE_COUNT; pipe++) {
                if (small_has[pipe]) {
                    (void)try_queue(pipe, small_buf[pipe], small_len[pipe]);
                }
            }
        }
    }
}
