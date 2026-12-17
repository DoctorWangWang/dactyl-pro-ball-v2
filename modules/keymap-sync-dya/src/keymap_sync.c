// SPDX-License-Identifier: MIT
/*
 * Keymap + runtime macro/combo sync for the dual-image three-mode setup (plan A).
 *
 * Roles:
 *   AUTHORITY - right half slot A (BLE / wired, Studio over USB). Records every
 *               saved binding change and every persisted runtime macro/combo
 *               custom-settings row plus a per-entry version (Lamport clock)
 *               in NVS. With the shared NVS_A partition slot B sees the same
 *               rows. No radio code is compiled in.
 *   RELAY     - right half slot B (2.4G ESB peripheral). Mirrors slot A's rows
 *               to the dongle and writes the dongle's rows back into NVS_A so
 *               the next slot A boot picks them up.
 *   DONGLE    - 2.4G ESB central (replica). Applies received rows to its live
 *               keymap / custom settings immediately and reports its own edits
 *               back.
 *
 * Two row families travel over the same side channel:
 *   1. Keymap bindings: (layer id, storage index, CRC16 behavior local id,
 *      param1, param2, ver). Fixed 16-byte entries.
 *   2. Runtime macro / combo custom settings: raw NVS rows of the
 *      "custom_settings/cormoran__runtime_macro/..." and
 *      "custom_settings/cormoran__runtime_combo/..." subtrees, as (relative key,
 *      deleted tombstone flag, raw value bytes, ver). Variable length, sent
 *      chunked. Deletions are carried as tombstones with their version so a
 *      delete made on one side is not resurrected by the other.
 *
 * Behavior local ids are the CRC16 of the behavior name on both sides
 * (CONFIG_ZMK_BEHAVIOR_LOCAL_ID_TYPE_CRC16), so keymap entries map by id
 * alone. Rows naming a behavior the receiver lacks (e.g. &bt on the dongle)
 * stay in the table so both digests agree, but are not applied to the
 * receiver's live keymap.
 *
 * Versions are Lamport: a local save bumps clock and stamps changed entries;
 * receiving an entry sets clock = max(clock, entry.ver). Merging:
 *   - different content, different ver : higher ver wins
 *   - same ver, different content      : right half (RELAY) wins, dongle accepts
 *   - same content                     : keep local, adopt higher ver
 *
 * Offline edits need no pending flag: the entry tables live in NVS and are
 * compared by digest on every 2.4G hello, so any divergence is reconciled on
 * the next 2.4G session.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <zmk/behavior.h>
#include <zmk/keymap.h>
#include <zmk/matrix.h>
#include <zmk/physical_layouts.h>

#include <cormoran/zmk/custom_settings.h>
#include <cormoran/zmk/custom_settings_sync.h>

#define ROLE_AUTHORITY IS_ENABLED(CONFIG_ZMK_KEYMAP_SYNC_DYA_ROLE_AUTHORITY)
#define ROLE_RELAY IS_ENABLED(CONFIG_ZMK_KEYMAP_SYNC_DYA_ROLE_RELAY)
#define ROLE_DONGLE IS_ENABLED(CONFIG_ZMK_KEYMAP_SYNC_DYA_ROLE_DONGLE)
#define HAS_NET (ROLE_RELAY || ROLE_DONGLE)

#if HAS_NET
#include "esb_link.h"

/* Defined in custom-settings (weak reference so builds without the module or
 * without the runtime combo feature still link). */
extern int zmk_custom_settings_reload_scope(const char *custom_subsystem_id) __attribute__((weak));
extern void zmk_runtime_combo_invalidate_cache(void) __attribute__((weak));
#endif

LOG_MODULE_REGISTER(keymap_sync, CONFIG_ZMK_LOG_LEVEL);

#define KSYNC_LAYERS CONFIG_ZMK_KEYMAP_SYNC_DYA_LAYERS
#define KSYNC_KEYS CONFIG_ZMK_KEYMAP_SYNC_DYA_KEYS
#define KSYNC_TABLE_MAX (KSYNC_LAYERS * KSYNC_KEYS)
#define KSYNC_PER_FRAME 2
#define KSYNC_FRAMES_MAX DIV_ROUND_UP(KSYNC_TABLE_MAX, KSYNC_PER_FRAME)
#define KSYNC_FRAME_MAX 48
#define KSYNC_SUMMARY_LEN 26 /* + km/cs reset generation */

#define KSYNC_TAG_UP 0xFE
#define KSYNC_TAG_DN 0xFD
#define KSYNC_DN_NOTIFY 5 /* receiver saved a local edit: wake the relay now */

/* Runtime macro / combo custom-settings rows mirrored between the halves. */
#define KSYNC_CS_STORE_PREFIX "custom_settings/"
#define KSYNC_CS_VER_PREFIX "ksync/cs/"
#define KSYNC_CS_MACRO_REL "cormoran__runtime_macro/"
#define KSYNC_CS_COMBO_REL "cormoran__runtime_combo/"
#define KSYNC_CS_ENTRIES 64 /* 16 macro slots + tap_ms + 3 combo arrays (8 each + size) + 3 globals */
#define KSYNC_CS_KEY_MAX 48 /* relative key incl. NUL */
#define KSYNC_CS_VAL_MAX 288
/* Macro pool raised to 2048 B (16 macros); combo arrays + globals take up to
 * ~1 KB, so keep the arena above their combined worst case. */
#define KSYNC_CS_ARENA_BYTES 4096
#define KSYNC_CS_REC_HEADER 8
#define KSYNC_CS_REC_MAX (KSYNC_CS_REC_HEADER + KSYNC_CS_KEY_MAX + KSYNC_CS_VAL_MAX)
#define KSYNC_CS_CHUNK (KSYNC_FRAME_MAX - 6)

BUILD_ASSERT((ROLE_AUTHORITY + ROLE_RELAY + ROLE_DONGLE) == 1,
             "select exactly one sync role");
BUILD_ASSERT(ZMK_KEYMAP_LEN == KSYNC_KEYS, "sync key count must match the matrix transform");
#if !ROLE_RELAY
BUILD_ASSERT(ZMK_KEYMAP_LAYERS_LEN == KSYNC_LAYERS, "sync layer count must match keymap layers");
#endif
BUILD_ASSERT(KSYNC_FRAMES_MAX <= 255, "keymap frame index must fit in a byte");
BUILD_ASSERT(KSYNC_SUMMARY_LEN <= KSYNC_FRAME_MAX, "summary frame does not fit");
BUILD_ASSERT(KSYNC_CS_REC_MAX <= 65535, "cs record too large");
BUILD_ASSERT(sizeof(KSYNC_CS_MACRO_REL) - 1 == sizeof(KSYNC_CS_COMBO_REL) - 1,
             "subsystem relative prefixes must have equal length");

#if HAS_NET
BUILD_ASSERT(KSYNC_TAG_UP == ESB_KEYMAP_SYNC_UP_TAG, "uplink tag drift");
BUILD_ASSERT(KSYNC_TAG_DN == ESB_KEYMAP_SYNC_DOWN_TAG, "downlink tag drift");
BUILD_ASSERT(KSYNC_FRAME_MAX == ESB_KEYMAP_SYNC_FRAME_MAX,
             "sync channel needs CONFIG_ZMK_SPLIT_ESB_MAX_PAYLOAD=48");
#endif

/* Same layout as zmk_behavior_binding_setting in ZMK's keymap.c: the NVS rows
 * are shared verbatim with ZMK's own keymap storage. */
struct ks_binding_setting {
    zmk_behavior_local_id_t behavior_local_id;
    uint32_t param1;
    uint32_t param2;
} __packed;

struct ks_entry {
    uint16_t behavior_id;
    uint8_t layer;
    uint8_t pos; /* storage index, as in keymap/l/<layer>/<pos> */
    uint32_t param1;
    uint32_t param2;
    uint32_t ver;
} __packed;

BUILD_ASSERT(sizeof(struct ks_entry) == 16, "entry wire layout drifted");
BUILD_ASSERT(offsetof(struct ks_entry, ver) == 12, "digest must cover only the binding fields");

#if HAS_NET
struct ks_summary {
    uint32_t clock;
    uint16_t km_count;
    uint32_t km_digest;
    uint16_t cs_count;
    uint32_t cs_digest;
    uint32_t km_reset_ver;
    uint32_t cs_reset_ver;
};

struct ks_frame {
    uint8_t len;
    uint8_t data[KSYNC_FRAME_MAX];
};
#endif

static struct ks_entry ks_table[KSYNC_TABLE_MAX];
static uint16_t ks_count;
static uint32_t ks_clock;
static uint32_t ks_clock_saved;
static uint32_t ks_km_reset_ver;
static uint32_t ks_cs_reset_ver;
static bool ks_in_peer_reset;
static bool ks_loaded;
static bool __maybe_unused ks_applying;
static bool __maybe_unused ks_need_save;

/* Protects the in-RAM mirror tables / clock against the Studio RPC thread's
 * local-save hooks racing the system workqueue (sync RX + folded flash
 * writes). Never held across custom-settings calls (lock order is
 * custom_settings_lock -> ks_data_lock). */
K_MUTEX_DEFINE(ks_data_lock);

#define KSYNC_VER_WORDS DIV_ROUND_UP(KSYNC_KEYS, 8)
static uint8_t ks_ver_dirty[KSYNC_LAYERS][KSYNC_VER_WORDS];

#if !HAS_NET
/* Slot A keeps no live CS mirror table: queue ksync/cs version writes and
 * fold a burst of custom-settings rows into one deferred flash batch. */
#define KS_AUTH_PEND_MAX 16
struct ks_pend_cs_ver {
    char key[KSYNC_CS_KEY_MAX];
    uint32_t ver;
};
static struct ks_pend_cs_ver ks_pend_cs[KS_AUTH_PEND_MAX];
static uint8_t ks_pend_cs_len;
#endif

#if ROLE_DONGLE
#define KD_DIRTY_KM 0x01
#define KD_DIRTY_CS 0x02
static uint8_t kd_dirty;
static bool kd_synced_valid;
static struct ks_summary kd_synced_summary;
static void kd_schedule_notify(void);
#endif

static void ks_flush_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(ks_flush_work, ks_flush_work_fn);
static void ks_schedule_flush(int delay_ms) {
    k_work_reschedule(&ks_flush_work, K_MSEC(delay_ms));
}

/* ------------------------------------------------------------------------- */
/* Entry table                                                               */
/* ------------------------------------------------------------------------- */

static int ks_find(uint8_t layer, uint8_t pos) {
    for (uint16_t i = 0; i < ks_count; i++) {
        if (ks_table[i].layer == layer && ks_table[i].pos == pos) {
            return (int)i;
        }
    }
    return -1;
}

static int ks_lower_bound(uint8_t layer, uint8_t pos) {
    int lo = 0;
    int hi = (int)ks_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (ks_table[mid].layer < layer ||
            (ks_table[mid].layer == layer && ks_table[mid].pos < pos)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static void ks_put(const struct ks_entry *e) {
    int idx = ks_find(e->layer, e->pos);
    if (idx >= 0) {
        ks_table[idx] = *e;
        return;
    }
    if (ks_count >= KSYNC_TABLE_MAX) {
        return;
    }
    int at = ks_lower_bound(e->layer, e->pos);
    memmove(&ks_table[at + 1], &ks_table[at], (ks_count - (uint16_t)at) * sizeof(struct ks_entry));
    ks_table[at] = *e;
    ks_count++;
}

static bool __maybe_unused ks_content_equal(const struct ks_entry *a, const struct ks_entry *b) {
    return a->behavior_id == b->behavior_id && a->param1 == b->param1 && a->param2 == b->param2;
}

static int __maybe_unused ks_storage_to_pos(uint8_t storage) {
    const uint32_t *map = NULL;
    int ret = zmk_physical_layouts_get_selected_to_stock_position_map(&map);
    if (ret > 0 && map != NULL) {
        for (int p = 0; p < ret; p++) {
            if (map[p] == storage) {
                return p;
            }
        }
        return -ENOENT;
    }
    return (storage < ZMK_KEYMAP_LEN) ? (int)storage : -ENOENT;
}

/* ------------------------------------------------------------------------- */
/* NVS access (keymap/l/<layer>/<pos>, ksync/v/<layer>/<pos>, ksync/clock,   */
/* ksync/cs/<relative custom-settings key>)                                   */
/* ------------------------------------------------------------------------- */

static void __maybe_unused ks_nvs_write_keymap(uint8_t layer, uint8_t pos, uint16_t behavior_id,
                                               uint32_t p1, uint32_t p2) {
    struct ks_binding_setting s = {
        .behavior_local_id = behavior_id,
        .param1 = p1,
        .param2 = p2,
    };
    size_t len = sizeof(s);
    if (s.param2 == 0) {
        len -= 4;
        if (s.param1 == 0) {
            len -= 4;
        }
    }
    char name[24];
    snprintf(name, sizeof(name), "keymap/l/%u/%u", layer, pos);
    int ret = settings_save_one(name, &s, len);
    if (ret < 0) {
        LOG_WRN("save %s failed: %d", name, ret);
    }
}

static void ks_write_ver_raw(uint8_t layer, uint8_t pos, uint32_t ver) {
    char name[24];
    snprintf(name, sizeof(name), "ksync/v/%u/%u", layer, pos);
    int ret = settings_save_one(name, &ver, sizeof(ver));
    if (ret < 0) {
        LOG_WRN("save %s failed: %d", name, ret);
    }
}

static void __maybe_unused ks_cs_ver_write_raw(const char *relkey, uint32_t ver) {
    char name[80];
    int n = snprintf(name, sizeof(name), KSYNC_CS_VER_PREFIX "%s", relkey);
    if (n <= 0 || n >= (int)sizeof(name)) {
        LOG_WRN("cs ver name too long");
        return;
    }
    int ret = settings_save_one(name, &ver, sizeof(ver));
    if (ret < 0) {
        LOG_WRN("save %s failed: %d", name, ret);
    }
}

#if !HAS_NET
static void __maybe_unused ks_cs_write_ver(const char *relkey, uint32_t ver) {
    bool queued = false;
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    for (uint8_t i = 0; i < ks_pend_cs_len; i++) {
        if (strcmp(ks_pend_cs[i].key, relkey) == 0) {
            ks_pend_cs[i].ver = ver;
            queued = true;
            break;
        }
    }
    if (!queued && ks_pend_cs_len < KS_AUTH_PEND_MAX) {
        snprintf(ks_pend_cs[ks_pend_cs_len].key, KSYNC_CS_KEY_MAX, "%s", relkey);
        ks_pend_cs[ks_pend_cs_len].ver = ver;
        ks_pend_cs_len++;
        queued = true;
    }
    k_mutex_unlock(&ks_data_lock);
    if (queued) {
        ks_schedule_flush(50);
    } else {
        /* Burst overflow: write this one through immediately. */
        ks_cs_ver_write_raw(relkey, ver);
    }
}
#endif

static void ks_persist_clock(void) {
    ks_schedule_flush(50);
}

static int ks_parse_pair(const char *s, uint32_t *a, uint32_t *b) {
    char *end;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '/') {
        return -EINVAL;
    }
    const char *s2 = end + 1;
    unsigned long w = strtoul(s2, &end, 10);
    if (end == s2 || *end != '\0') {
        return -EINVAL;
    }
    *a = (uint32_t)v;
    *b = (uint32_t)w;
    return 0;
}

/* Relative custom-settings key (after "custom_settings/") for the two
 * runtime subsystems this module mirrors. */
static bool __maybe_unused ks_relkey_allowed(const char *relkey) {
    return strncmp(relkey, KSYNC_CS_MACRO_REL, sizeof(KSYNC_CS_MACRO_REL) - 1) == 0 ||
           strncmp(relkey, KSYNC_CS_COMBO_REL, sizeof(KSYNC_CS_COMBO_REL) - 1) == 0;
}

#if ROLE_AUTHORITY || ROLE_DONGLE
static const char *ks_relkey_from_full_name(const char *name) {
    const size_t plen = sizeof(KSYNC_CS_STORE_PREFIX) - 1;
    if (name == NULL || strncmp(name, KSYNC_CS_STORE_PREFIX, plen) != 0) {
        return NULL;
    }
    const char *relkey = name + plen;
    return ks_relkey_allowed(relkey) ? relkey : NULL;
}
#endif

static int ks_keymap_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
                        void *param) {
    ARG_UNUSED(param);
    if (key[0] != 'l' || key[1] != '/') {
        return 0; /* l_n/<id> layer names, layer_order */
    }
    uint32_t layer, pos;
    if (ks_parse_pair(key + 2, &layer, &pos) < 0 || layer >= KSYNC_LAYERS || pos >= KSYNC_KEYS) {
        return 0;
    }
    if (len < sizeof(zmk_behavior_local_id_t) || len > sizeof(struct ks_binding_setting)) {
        return 0;
    }
    struct ks_binding_setting s = {0};
    if (read_cb(cb_arg, &s, len) <= 0) {
        return 0;
    }
    struct ks_entry e = {
        .behavior_id = s.behavior_local_id,
        .layer = (uint8_t)layer,
        .pos = (uint8_t)pos,
        .param1 = s.param1,
        .param2 = s.param2,
        .ver = 0,
    };
    ks_put(&e);
    return 0;
}

static int ks_meta_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
                      void *param) {
    ARG_UNUSED(param);
    if (strcmp(key, "km_reset") == 0 || strcmp(key, "cs_reset") == 0) {
        uint32_t v = 0;
        if (len >= sizeof(v) && read_cb(cb_arg, &v, sizeof(v)) == (ssize_t)sizeof(v)) {
            if (key[0] == 'k') {
                ks_km_reset_ver = v;
            } else {
                ks_cs_reset_ver = v;
            }
            if (v > ks_clock) {
                ks_clock = v;
            }
        }
        return 0;
    }
    if (strcmp(key, "clock") == 0) {
        uint32_t v = 0;
        if (len >= sizeof(v) && read_cb(cb_arg, &v, sizeof(v)) == (ssize_t)sizeof(v) &&
            v > ks_clock) {
            ks_clock = v;
        }
        return 0;
    }
    if (key[0] == 'v' && key[1] == '/') {
        uint32_t layer, pos, ver = 0;
        if (ks_parse_pair(key + 2, &layer, &pos) < 0 || len < sizeof(ver)) {
            return 0;
        }
        if (read_cb(cb_arg, &ver, sizeof(ver)) != (ssize_t)sizeof(ver)) {
            return 0;
        }
        int idx = ks_find((uint8_t)layer, (uint8_t)pos);
        if (idx >= 0) {
            ks_table[idx].ver = ver;
            if (ver > ks_clock) {
                ks_clock = ver;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Custom-settings mirror table (relay + dongle only)                        */
/* ------------------------------------------------------------------------- */

#if HAS_NET

struct ks_cs_entry {
    uint16_t val_off;
    uint16_t val_len;
    uint32_t ver;
    uint8_t deleted;
    uint8_t ver_dirty;
    uint8_t key_len;
    char key[KSYNC_CS_KEY_MAX];
};

struct ks_cs_rec_view {
    char key[KSYNC_CS_KEY_MAX];
    const uint8_t *val;
    uint16_t val_len;
    uint32_t ver;
    bool deleted;
};

static struct ks_cs_entry ks_cs_table[KSYNC_CS_ENTRIES];
static uint16_t ks_cs_count;
static uint16_t ks_cs_used;
static uint8_t ks_cs_arena[KSYNC_CS_ARENA_BYTES];
static uint8_t ks_cs_arena_tmp[KSYNC_CS_ARENA_BYTES];
static uint8_t ks_cs_rec_scratch[KSYNC_CS_REC_MAX];
static uint8_t ks_cs_cb_buf[KSYNC_CS_VAL_MAX];

#if ROLE_DONGLE
static bool ks_cs_macro_dirty;
static bool ks_cs_combo_dirty;
#endif

static int __maybe_unused ks_cs_find(const char *key) {
    for (uint16_t i = 0; i < ks_cs_count; i++) {
        if (strcmp(ks_cs_table[i].key, key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void ks_cs_write_ver(const char *relkey, uint32_t ver) {
    int idx = ks_cs_find(relkey);
    if (idx >= 0) {
        ks_cs_table[idx].ver = ver;
        ks_cs_table[idx].ver_dirty = 1;
    }
    ks_schedule_flush(50);
}

/* Insert or update one record. `deleted` rows carry no value (tombstone). */
static int ks_cs_put(const char *key, bool deleted, const uint8_t *val, uint16_t val_len,
                     uint32_t ver) {
    if (key == NULL || key[0] == '\0') {
        return -EINVAL;
    }
    size_t klen = strlen(key);
    if (klen >= KSYNC_CS_KEY_MAX) {
        return -ENAMETOOLONG;
    }
    if (deleted) {
        val_len = 0;
    }
    if (val_len > KSYNC_CS_VAL_MAX || (val_len > 0 && val == NULL)) {
        return -EINVAL;
    }

    int idx = ks_cs_find(key);
    if (idx < 0) {
        if (ks_cs_count >= KSYNC_CS_ENTRIES) {
            LOG_WRN("cs table full, dropping %s", key);
            return -ENOSPC;
        }
        int at = 0;
        while (at < (int)ks_cs_count && strcmp(ks_cs_table[at].key, key) < 0) {
            at++;
        }
        memmove(&ks_cs_table[at + 1], &ks_cs_table[at],
                ((size_t)ks_cs_count - (size_t)at) * sizeof(ks_cs_table[0]));
        memset(&ks_cs_table[at], 0, sizeof(ks_cs_table[0]));
        memcpy(ks_cs_table[at].key, key, klen + 1);
        ks_cs_table[at].key_len = (uint8_t)klen;
        ks_cs_count++;
        idx = at;
    }

    size_t needed = val_len;
    for (uint16_t i = 0; i < ks_cs_count; i++) {
        if (i != (uint16_t)idx) {
            needed += ks_cs_table[i].val_len;
        }
    }
    if (needed > KSYNC_CS_ARENA_BYTES) {
        LOG_WRN("cs arena full, dropping update for %s", key);
        return -ENOSPC;
    }

    /* Repack values into the scratch arena, swapping in the new value. */
    uint16_t off = 0;
    for (uint16_t i = 0; i < ks_cs_count; i++) {
        struct ks_cs_entry *e = &ks_cs_table[i];
        if (i == (uint16_t)idx) {
            e->deleted = deleted ? 1u : 0u;
            e->ver = ver;
            e->val_len = val_len;
            e->val_off = off;
            if (val_len > 0) {
                memcpy(&ks_cs_arena_tmp[off], val, val_len);
                off = (uint16_t)(off + val_len);
            }
        } else if (e->val_len > 0) {
            memcpy(&ks_cs_arena_tmp[off], &ks_cs_arena[e->val_off], e->val_len);
            e->val_off = off;
            off = (uint16_t)(off + e->val_len);
        } else {
            e->val_off = off;
        }
    }
    if (off > 0) {
        memcpy(ks_cs_arena, ks_cs_arena_tmp, off);
    }
    ks_cs_used = off;
    return idx;
}

static uint32_t ks_cs_digest(void) {
    uint32_t h = 2166136261u;
    for (uint16_t i = 0; i < ks_cs_count; i++) {
        const struct ks_cs_entry *e = &ks_cs_table[i];
        for (uint8_t j = 0; j < e->key_len; j++) {
            h ^= (uint8_t)e->key[j];
            h *= 16777619u;
        }
        h ^= e->deleted ? 1u : 0u;
        h *= 16777619u;
        h ^= (uint8_t)(e->val_len & 0xff);
        h *= 16777619u;
        h ^= (uint8_t)(e->val_len >> 8);
        h *= 16777619u;
        if (!e->deleted) {
            for (uint16_t j = 0; j < e->val_len; j++) {
                h ^= ks_cs_arena[e->val_off + j];
                h *= 16777619u;
            }
        }
    }
    h ^= (uint32_t)ks_cs_count;
    h *= 16777619u;
    return h;
}

static uint16_t ks_cs_serialize(uint16_t idx, uint8_t *out) {
    const struct ks_cs_entry *e = &ks_cs_table[idx];
    out[0] = e->key_len;
    out[1] = e->deleted ? 1u : 0u;
    sys_put_le16(e->val_len, &out[2]);
    sys_put_le32(e->ver, &out[4]);
    memcpy(&out[KSYNC_CS_REC_HEADER], e->key, e->key_len);
    if (!e->deleted && e->val_len > 0) {
        memcpy(&out[KSYNC_CS_REC_HEADER + e->key_len], &ks_cs_arena[e->val_off], e->val_len);
    }
    return (uint16_t)(KSYNC_CS_REC_HEADER + e->key_len + (e->deleted ? 0 : e->val_len));
}

static bool ks_cs_parse_record(const uint8_t *rec, uint16_t len, struct ks_cs_rec_view *v) {
    if (len < KSYNC_CS_REC_HEADER) {
        return false;
    }
    uint8_t klen = rec[0];
    bool deleted = rec[1] != 0;
    uint16_t vlen = sys_get_le16(&rec[2]);
    uint32_t ver = sys_get_le32(&rec[4]);
    if (klen == 0 || klen >= KSYNC_CS_KEY_MAX || vlen > KSYNC_CS_VAL_MAX) {
        return false;
    }
    if ((uint32_t)KSYNC_CS_REC_HEADER + klen + vlen != len) {
        return false;
    }
    if (deleted && vlen != 0) {
        return false;
    }
    memcpy(v->key, &rec[KSYNC_CS_REC_HEADER], klen);
    v->key[klen] = '\0';
    if (!ks_relkey_allowed(v->key)) {
        return false;
    }
    v->val = &rec[KSYNC_CS_REC_HEADER + klen];
    v->val_len = vlen;
    v->ver = ver;
    v->deleted = deleted;
    return true;
}

/* Build chunk frame `frame_idx` of the whole custom-settings table.
 * Frame layout: [tag][type][rid][rtotal][seq][nseq][chunk...] */
static int ks_cs_build_frame(uint8_t tag, uint8_t type, uint16_t frame_idx, uint8_t *out) {
    uint16_t acc = 0;
    for (uint16_t i = 0; i < ks_cs_count; i++) {
        uint16_t rec_len = (uint16_t)(KSYNC_CS_REC_HEADER + ks_cs_table[i].key_len +
                                      ks_cs_table[i].val_len);
        uint8_t nseq = (uint8_t)DIV_ROUND_UP(rec_len, KSYNC_CS_CHUNK);
        if (frame_idx < (uint16_t)(acc + nseq)) {
            uint8_t seq = (uint8_t)(frame_idx - acc);
            uint16_t ser_len = ks_cs_serialize(i, ks_cs_rec_scratch);
            uint16_t remain = (uint16_t)(ser_len - (uint16_t)seq * KSYNC_CS_CHUNK);
            uint16_t chunk = MIN((uint16_t)KSYNC_CS_CHUNK, remain);
            out[0] = tag;
            out[1] = type;
            out[2] = (uint8_t)i;
            out[3] = (uint8_t)ks_cs_count;
            out[4] = seq;
            out[5] = nseq;
            memcpy(&out[6], &ks_cs_rec_scratch[(uint16_t)seq * KSYNC_CS_CHUNK], chunk);
            return (int)(6 + chunk);
        }
        acc = (uint16_t)(acc + nseq);
    }
    return 0;
}

static void ks_cs_write_nvs_index(int idx) {
    struct ks_cs_entry *e = &ks_cs_table[idx];
    char name[80];
    int n = snprintf(name, sizeof(name), KSYNC_CS_STORE_PREFIX "%s", e->key);
    if (n <= 0 || n >= (int)sizeof(name)) {
        return;
    }
    if (e->deleted) {
        (void)settings_delete(name);
    } else {
        int ret = settings_save_one(name, &ks_cs_arena[e->val_off], e->val_len);
        if (ret < 0) {
            LOG_WRN("save %s failed: %d", name, ret);
        }
    }
    ks_cs_write_ver(e->key, e->ver);
}

/* Merge one remote record; true when our table content changed. */
static bool ks_cs_merge_remote(const struct ks_cs_rec_view *r) {
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    int idx = ks_cs_find(r->key);
    if (idx >= 0) {
        struct ks_cs_entry *l = &ks_cs_table[idx];
        bool same = l->deleted == r->deleted &&
                    (r->deleted || (l->val_len == r->val_len &&
                                    memcmp(&ks_cs_arena[l->val_off], r->val, r->val_len) == 0));
        if (same) {
            if (r->ver > l->ver) {
                l->ver = r->ver;
                l->ver_dirty = 1;
            }
            if (r->ver > ks_clock) {
                ks_clock = r->ver;
            }
            k_mutex_unlock(&ks_data_lock);
            ks_schedule_flush(50);
            return false;
        }
        if (l->ver > r->ver) {
            k_mutex_unlock(&ks_data_lock);
            return false;
        }
#if ROLE_RELAY
        if (l->ver == r->ver) {
            k_mutex_unlock(&ks_data_lock);
            return false; /* tie: the right half is the authority */
        }
#endif
    }

    int at = ks_cs_put(r->key, r->deleted, r->val, r->val_len, r->ver);
    if (at < 0) {
        k_mutex_unlock(&ks_data_lock);
        return false;
    }
    ks_cs_table[at].ver_dirty = 1;
    ks_cs_write_nvs_index(at);
#if ROLE_DONGLE
    if (strncmp(r->key, KSYNC_CS_MACRO_REL, sizeof(KSYNC_CS_MACRO_REL) - 1) == 0) {
        ks_cs_macro_dirty = true;
    } else if (strncmp(r->key, KSYNC_CS_COMBO_REL, sizeof(KSYNC_CS_COMBO_REL) - 1) == 0) {
        ks_cs_combo_dirty = true;
    }
#endif
    if (r->ver > ks_clock) {
        ks_clock = r->ver;
    }
    k_mutex_unlock(&ks_data_lock);
    ks_schedule_flush(50);
    return true;
}

static int ks_cs_live_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
                         void *param) {
    ARG_UNUSED(param);
    if (!ks_relkey_allowed(key) || strlen(key) >= KSYNC_CS_KEY_MAX) {
        return 0;
    }
    if (len == 0 || len > KSYNC_CS_VAL_MAX) {
        return 0;
    }
    ssize_t got = read_cb(cb_arg, ks_cs_cb_buf, len);
    if (got <= 0) {
        return 0;
    }
    (void)ks_cs_put(key, false, ks_cs_cb_buf, (uint16_t)got, 0);
    return 0;
}

static int ks_cs_meta_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
                         void *param) {
    ARG_UNUSED(param);
    if (!ks_relkey_allowed(key) || len < sizeof(uint32_t)) {
        return 0;
    }
    uint32_t ver = 0;
    if (read_cb(cb_arg, &ver, sizeof(ver)) != (ssize_t)sizeof(ver)) {
        return 0;
    }
    int idx = ks_cs_find(key);
    if (idx >= 0) {
        ks_cs_table[idx].ver = ver;
    } else {
        (void)ks_cs_put(key, true, NULL, 0, ver);
    }
    if (ver > ks_clock) {
        ks_clock = ver;
    }
    return 0;
}

#endif /* HAS_NET */

static void ks_load(void) {
    if (ks_loaded) {
        return;
    }
    ks_count = 0;
    ks_clock = 0;
    (void)settings_load_subtree_direct("keymap", ks_keymap_cb, NULL);
#if HAS_NET
    ks_cs_count = 0;
    ks_cs_used = 0;
    (void)settings_load_subtree_direct("custom_settings", ks_cs_live_cb, NULL);
#endif
    (void)settings_load_subtree_direct("ksync", ks_meta_cb, NULL);
#if HAS_NET
    (void)settings_load_subtree_direct("ksync/cs", ks_cs_meta_cb, NULL);
#endif
    ks_clock_saved = ks_clock;
    ks_loaded = true;
    LOG_INF("keymap table loaded: %u entries, clock %u", (unsigned)ks_count,
            (unsigned)ks_clock);
}

/* ------------------------------------------------------------------------- */
/* Folded persistence flush (versions + clock + dongle notify)               */
/* ------------------------------------------------------------------------- */

static void ks_flush_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    bool retry = false;

    /* Keymap row versions: write each dirty row once with the current table ver. */
    for (int l = 0; l < KSYNC_LAYERS; l++) {
        for (int p = 0; p < KSYNC_KEYS; p++) {
            if ((ks_ver_dirty[l][p / 8] & BIT(p % 8)) == 0) {
                continue;
            }
            uint32_t ver = 0;
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            int idx = ks_find((uint8_t)l, (uint8_t)p);
            if (idx >= 0) {
                ver = ks_table[idx].ver;
            } else {
                ks_ver_dirty[l][p / 8] &= (uint8_t)~BIT(p % 8);
            }
            k_mutex_unlock(&ks_data_lock);
            if (idx < 0) {
                continue;
            }
            ks_write_ver_raw((uint8_t)l, (uint8_t)p, ver);
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            idx = ks_find((uint8_t)l, (uint8_t)p);
            if (idx >= 0 && ks_table[idx].ver == ver) {
                ks_ver_dirty[l][p / 8] &= (uint8_t)~BIT(p % 8);
            }
            k_mutex_unlock(&ks_data_lock);
        }
    }

    /* Custom-settings (macro/combo) row versions. */
#if HAS_NET
    for (;;) {
        char key[KSYNC_CS_KEY_MAX];
        uint32_t ver = 0;
        bool found = false;
        k_mutex_lock(&ks_data_lock, K_FOREVER);
        for (uint16_t i = 0; i < ks_cs_count; i++) {
            if (ks_cs_table[i].ver_dirty) {
                snprintf(key, sizeof(key), "%s", ks_cs_table[i].key);
                ver = ks_cs_table[i].ver;
                found = true;
                break;
            }
        }
        k_mutex_unlock(&ks_data_lock);
        if (!found) {
            break;
        }
        ks_cs_ver_write_raw(key, ver);
        k_mutex_lock(&ks_data_lock, K_FOREVER);
        int idx = ks_cs_find(key);
        if (idx >= 0 && ks_cs_table[idx].ver == ver) {
            ks_cs_table[idx].ver_dirty = 0;
        }
        k_mutex_unlock(&ks_data_lock);
    }
#else
    for (;;) {
        char key[KSYNC_CS_KEY_MAX];
        uint32_t ver = 0;
        bool found = false;
        k_mutex_lock(&ks_data_lock, K_FOREVER);
        if (ks_pend_cs_len > 0) {
            snprintf(key, sizeof(key), "%s", ks_pend_cs[0].key);
            ver = ks_pend_cs[0].ver;
            ks_pend_cs_len--;
            if (ks_pend_cs_len > 0) {
                memmove(&ks_pend_cs[0], &ks_pend_cs[1],
                        ks_pend_cs_len * sizeof(ks_pend_cs[0]));
            }
            found = true;
        }
        k_mutex_unlock(&ks_data_lock);
        if (!found) {
            break;
        }
        ks_cs_ver_write_raw(key, ver);
    }
#endif

    /* Lamport clock. */
    uint32_t clock;
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    clock = ks_clock;
    k_mutex_unlock(&ks_data_lock);
    if (clock != ks_clock_saved) {
        if (settings_save_one("ksync/clock", &clock, sizeof(clock)) == 0) {
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            if (ks_clock == clock) {
                ks_clock_saved = clock;
            }
            k_mutex_unlock(&ks_data_lock);
        } else {
            retry = true;
        }
    }

#if ROLE_DONGLE
    kd_schedule_notify();
#endif
    if (retry) {
        ks_schedule_flush(200);
    }
}

/* Flush pending metadata before a deliberate mode switch / reset so a just
 * saved edit is never stranded in RAM. */
void zmk_keymap_sync_flush_now(void) {
    (void)k_work_cancel_delayable(&ks_flush_work);
    ks_flush_work_fn(NULL);
}

/* ------------------------------------------------------------------------- */
/* Studio save hooks (authority and dongle both edit their keymap locally)    */
/* ------------------------------------------------------------------------- */

#if ROLE_AUTHORITY || ROLE_DONGLE

static uint8_t ks_dirty[KSYNC_LAYERS][DIV_ROUND_UP(KSYNC_KEYS, 8)];

static bool ks_dirty_any(void) {
    for (int l = 0; l < KSYNC_LAYERS; l++) {
        for (int b = 0; b < DIV_ROUND_UP(KSYNC_KEYS, 8); b++) {
            if (ks_dirty[l][b] != 0) {
                return true;
            }
        }
    }
    return false;
}

void zmk_keymap_sync_on_set(zmk_keymap_layer_id_t layer_id, uint16_t binding_idx,
                            uint16_t storage_idx, const struct zmk_behavior_binding *binding) {
    ARG_UNUSED(binding_idx);
    ARG_UNUSED(binding);
    if (ks_applying) {
        return;
    }
    if (layer_id >= KSYNC_LAYERS || storage_idx >= KSYNC_KEYS) {
        return;
    }
    ks_dirty[layer_id][storage_idx / 8] |= BIT(storage_idx % 8);
}

void zmk_keymap_sync_on_discard(void) {
    memset(ks_dirty, 0, sizeof(ks_dirty));
}

void zmk_keymap_sync_on_save(int ret) {
    if (ks_applying || ret < 0) {
        return;
    }
    if (!ks_loaded) {
        ks_load();
    }
    if (!ks_dirty_any()) {
        return;
    }
    bool wrote = false;
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    ks_clock++;
    uint32_t ver = ks_clock;
    for (int l = 0; l < KSYNC_LAYERS; l++) {
        for (int p = 0; p < KSYNC_KEYS; p++) {
            if ((ks_dirty[l][p / 8] & BIT(p % 8)) == 0) {
                continue;
            }
            ks_dirty[l][p / 8] &= (uint8_t)~BIT(p % 8);
            int pos = ks_storage_to_pos((uint8_t)p);
            if (pos < 0 || pos >= ZMK_KEYMAP_LEN) {
                continue;
            }
            const struct zmk_behavior_binding *b =
                zmk_keymap_get_layer_binding_at_idx((zmk_keymap_layer_id_t)l, (uint16_t)pos);
            if (!b || !b->behavior_dev) {
                continue;
            }
            zmk_behavior_local_id_t bid = zmk_behavior_get_local_id(b->behavior_dev);
            if (bid == UINT16_MAX) {
                continue;
            }
            struct ks_entry e = {
                .behavior_id = (uint16_t)bid,
                .layer = (uint8_t)l,
                .pos = (uint8_t)p,
                .param1 = b->param1,
                .param2 = b->param2,
                .ver = ver,
            };
            ks_put(&e);
            ks_ver_dirty[l][p / 8] |= (uint8_t)BIT(p % 8);
            wrote = true;
        }
    }
#if ROLE_DONGLE
    if (wrote) {
        kd_dirty |= KD_DIRTY_KM;
    }
#endif
    k_mutex_unlock(&ks_data_lock);
    if (wrote) {
        ks_schedule_flush(50);
        LOG_DBG("local save synced %u entries, clock %u", (unsigned)ks_count,
                (unsigned)ks_clock);
#if ROLE_DONGLE
        kd_schedule_notify();
#endif
    }
}

/* Called by the custom-settings module after every persisted macro/combo row
 * write or deletion. Stamps a fresh version in RAM and defers version/clock
 * flash writes + relay notification until the RPC burst settles. */
void zmk_custom_settings_sync_on_persist(const char *name, const uint8_t *data, size_t len,
                                         bool present) {
    const char *relkey = ks_relkey_from_full_name(name);
    if (relkey == NULL) {
        return;
    }
    if (present && len > KSYNC_CS_VAL_MAX) {
        LOG_WRN("cs row %s too large (%u)", relkey, (unsigned)len);
        return;
    }
    if (!ks_loaded) {
        ks_load();
    }
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    ks_clock++;
    uint32_t ver = ks_clock;
#if HAS_NET
    int idx = ks_cs_put(relkey, !present, present ? data : NULL, present ? (uint16_t)len : 0,
                        ver);
    if (idx >= 0) {
        ks_cs_table[idx].ver_dirty = 1;
    }
#endif
#if ROLE_DONGLE
    kd_dirty |= KD_DIRTY_CS;
#endif
    k_mutex_unlock(&ks_data_lock);
#if !HAS_NET
    ks_cs_write_ver(relkey, ver);
#endif
    ks_schedule_flush(50);
#if ROLE_DONGLE
    kd_schedule_notify();
#endif
    LOG_DBG("local cs save %s present=%d, clock %u", relkey, (int)present, (unsigned)ver);
}

#if ROLE_DONGLE
static void kd_schedule_notify(void);
#endif

void zmk_keymap_sync_on_reset_settings(void) {
    if (ks_in_peer_reset) {
        return;
    }
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    ks_clock++;
    ks_km_reset_ver = ks_clock;
    ks_count = 0;
    memset(ks_ver_dirty, 0, sizeof(ks_ver_dirty));
#if ROLE_DONGLE
    kd_dirty |= KD_DIRTY_KM;
    kd_synced_valid = false;
#endif
    k_mutex_unlock(&ks_data_lock);
    (void)settings_save_one("ksync/km_reset", &ks_km_reset_ver, sizeof(ks_km_reset_ver));
    ks_schedule_flush(50);
#if ROLE_DONGLE
    kd_schedule_notify();
#endif
}

void zmk_custom_settings_sync_on_reset_scope(const char *custom_subsystem_id) {
    /* Only a full reset needs a generation marker; per-record resets already
     * arrive as deletion tombstones through on_persist. */
    if (custom_subsystem_id != NULL || ks_in_peer_reset) {
        return;
    }
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    ks_clock++;
    ks_cs_reset_ver = ks_clock;
#if HAS_NET
    ks_cs_count = 0;
#if ROLE_DONGLE
    ks_cs_macro_dirty = false;
    ks_cs_combo_dirty = false;
#endif
#endif
#if ROLE_DONGLE
    kd_dirty |= KD_DIRTY_CS;
    kd_synced_valid = false;
#else
    ks_pend_cs_len = 0;
#endif
    k_mutex_unlock(&ks_data_lock);
    (void)settings_save_one("ksync/cs_reset", &ks_cs_reset_ver, sizeof(ks_cs_reset_ver));
    ks_schedule_flush(50);
#if ROLE_DONGLE
    kd_schedule_notify();
#endif
}

#endif /* ROLE_AUTHORITY || ROLE_DONGLE */

/* ------------------------------------------------------------------------- */
/* Dongle: apply accepted entries to the live ZMK keymap / custom settings   */
/* ------------------------------------------------------------------------- */

#if ROLE_DONGLE

static bool ks_apply_to_memory(const struct ks_entry *e) {
    if (e->layer >= ZMK_KEYMAP_LAYERS_LEN) {
        return false;
    }
    const char *name =
        zmk_behavior_find_behavior_name_from_local_id((zmk_behavior_local_id_t)e->behavior_id);
    if (!name) {
        return false;
    }
    int pos = ks_storage_to_pos(e->pos);
    if (pos < 0 || pos >= ZMK_KEYMAP_LEN) {
        return false;
    }
    const struct zmk_behavior_binding *cur =
        zmk_keymap_get_layer_binding_at_idx((zmk_keymap_layer_id_t)e->layer, (uint16_t)pos);
    if (cur && cur->behavior_dev && strcmp(cur->behavior_dev, name) == 0 &&
        cur->param1 == e->param1 && cur->param2 == e->param2) {
        return false;
    }
    struct zmk_behavior_binding b = {
        .behavior_dev = name,
        .param1 = e->param1,
        .param2 = e->param2,
    };
    ks_applying = true;
    int ret = zmk_keymap_set_layer_binding_at_idx((zmk_keymap_layer_id_t)e->layer, (uint16_t)pos, b);
    ks_applying = false;
    return ret == 0;
}

static void ks_flush_save(void) {
    if (!ks_need_save) {
        return;
    }
    ks_need_save = false;
    ks_applying = true;
    int ret = zmk_keymap_save_changes();
    ks_applying = false;
    if (ret < 0) {
        LOG_WRN("saving applied entries failed: %d", ret);
    }
}

/* Apply mirrored macro/combo rows to the live custom settings: reset the
 * affected subsystems to defaults and reload their persisted records, then
 * rebuild runtime combo's decoded cache. */
static void ks_flush_cs_reload(void) {
    if (!ks_cs_macro_dirty && !ks_cs_combo_dirty) {
        return;
    }
    bool macro = ks_cs_macro_dirty;
    bool combo = ks_cs_combo_dirty;
    ks_cs_macro_dirty = false;
    ks_cs_combo_dirty = false;
    if (zmk_custom_settings_reload_scope != NULL) {
        if (macro) {
            int ret = zmk_custom_settings_reload_scope("cormoran__runtime_macro");
            if (ret < 0) {
                LOG_WRN("reload macro settings failed: %d", ret);
            }
        }
        if (combo) {
            int ret = zmk_custom_settings_reload_scope("cormoran__runtime_combo");
            if (ret < 0) {
                LOG_WRN("reload combo settings failed: %d", ret);
            }
        }
    }
    if (combo && zmk_runtime_combo_invalidate_cache != NULL) {
        zmk_runtime_combo_invalidate_cache();
    }
}

#else

static inline void ks_flush_cs_reload(void) {}

#endif /* ROLE_DONGLE */

#if HAS_NET
/* Apply keymap / custom-settings generation resets announced by the peer.
 * Clears the stale mirror + persisted override rows on this side so a reset
 * done on the other half (or the dongle) is not resurrected by the next sync. */
static void ks_apply_peer_resets(const struct ks_summary *s) {
    bool do_km = s->km_reset_ver > ks_km_reset_ver;
    bool do_cs = s->cs_reset_ver > ks_cs_reset_ver;

    if (s->clock > ks_clock) {
        ks_clock = s->clock;
    }
    if (!do_km && !do_cs) {
        return;
    }

    if (do_km) {
        for (;;) {
            uint8_t layer = 0;
            uint8_t pos = 0;
            bool found = false;
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            if (ks_count > 0) {
                layer = ks_table[0].layer;
                pos = ks_table[0].pos;
                found = true;
            }
            k_mutex_unlock(&ks_data_lock);
            if (!found) {
                break;
            }
            char name[24];
            snprintf(name, sizeof(name), "keymap/l/%u/%u", layer, pos);
            (void)settings_delete(name);
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            int idx = ks_find(layer, pos);
            if (idx >= 0) {
                memmove(&ks_table[idx], &ks_table[idx + 1],
                        (ks_count - (uint16_t)idx - 1) * sizeof(ks_table[0]));
                ks_count--;
            }
            k_mutex_unlock(&ks_data_lock);
        }
        (void)settings_delete("keymap/layer_order");
        for (int l = 0; l < KSYNC_LAYERS; l++) {
            char name[16];
            snprintf(name, sizeof(name), "keymap/l_n/%d", l);
            (void)settings_delete(name);
        }
        k_mutex_lock(&ks_data_lock, K_FOREVER);
        ks_count = 0;
        memset(ks_ver_dirty, 0, sizeof(ks_ver_dirty));
        ks_km_reset_ver = s->km_reset_ver;
        if (s->clock > ks_clock) {
            ks_clock = s->clock;
        }
#if ROLE_DONGLE
        kd_dirty &= (uint8_t)~KD_DIRTY_KM;
        kd_synced_valid = false;
#endif
        k_mutex_unlock(&ks_data_lock);
        (void)settings_save_one("ksync/km_reset", &ks_km_reset_ver, sizeof(ks_km_reset_ver));
#if ROLE_DONGLE
        ks_in_peer_reset = true;
        (void)zmk_keymap_reset_settings();
        ks_in_peer_reset = false;
        ks_need_save = false;
#endif
    }

    if (do_cs) {
        for (;;) {
            char key[KSYNC_CS_KEY_MAX];
            bool found = false;
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            if (ks_cs_count > 0) {
                snprintf(key, sizeof(key), "%s", ks_cs_table[0].key);
                found = true;
            }
            k_mutex_unlock(&ks_data_lock);
            if (!found) {
                break;
            }
            char name[80];
            snprintf(name, sizeof(name), KSYNC_CS_STORE_PREFIX "%s", key);
            (void)settings_delete(name);
            snprintf(name, sizeof(name), KSYNC_CS_VER_PREFIX "%s", key);
            (void)settings_delete(name);
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            int idx = ks_cs_find(key);
            if (idx >= 0) {
                memmove(&ks_cs_table[idx], &ks_cs_table[idx + 1],
                        (ks_cs_count - (uint16_t)idx - 1) * sizeof(ks_cs_table[0]));
                ks_cs_count--;
            }
            k_mutex_unlock(&ks_data_lock);
        }
        k_mutex_lock(&ks_data_lock, K_FOREVER);
        ks_cs_count = 0;
        ks_cs_reset_ver = s->cs_reset_ver;
        if (s->clock > ks_clock) {
            ks_clock = s->clock;
        }
#if ROLE_DONGLE
        ks_cs_macro_dirty = true;
        ks_cs_combo_dirty = true;
        kd_dirty &= (uint8_t)~KD_DIRTY_CS;
        kd_synced_valid = false;
#endif
        k_mutex_unlock(&ks_data_lock);
        (void)settings_save_one("ksync/cs_reset", &ks_cs_reset_ver, sizeof(ks_cs_reset_ver));
#if ROLE_DONGLE
        ks_flush_cs_reload();
#endif
    }
    ks_persist_clock();
}
#endif /* HAS_NET */

/* ------------------------------------------------------------------------- */
/* ESB side channel (relay + dongle)                                          */
/* ------------------------------------------------------------------------- */

#if HAS_NET

enum ks_up_msg {
    KS_UP_HELLO = 1, /* summary frame */
    KS_UP_POLL = 2,  /* [ack u16][pad] frames already received from dongle */
    KS_UP_DATA = 3,  /* [idx u8][total u8][n u8][keymap entries...] */
    KS_UP_END = 4,   /* summary frame */
    KS_UP_ACK = 5,   /* summary frame: final merge digest */
    KS_UP_CS = 6,    /* [rid u8][rtotal u8][seq u8][nseq u8][chunk...] */
};

enum ks_dn_msg {
    KS_DN_DONE = 1,   /* summary frame: already in sync */
    KS_DN_REQ = 2,    /* summary frame: send me your rows */
    KS_DN_DATA = 3,   /* [idx u8][total u8][n u8][keymap entries...] */
    KS_DN_END = 4,    /* summary frame: merged rows done */
    KS_DN_NOTIFY = 5, /* receiver saved a local edit: wake relay */
    KS_DN_CS = 6,     /* [rid u8][rtotal u8][seq u8][nseq u8][chunk...] */
    /* Dongle has local edits the relay lacks (relay table unchanged): relay
     * only polls while dongle sends its rows, skipping the relay upload. */
    KS_DN_SEND = 7,    /* summary frame */
    KS_DN_SEND_CS = 8, /* summary frame: only custom-settings rows changed */
    KS_DN_RESET = 9,   /* summary frame: dongle did a keymap/CS reset */
};

K_MSGQ_DEFINE(ks_rx_msgq, sizeof(struct ks_frame), 8, 4);

static void ks_rx_work_fn(struct k_work *work);
static K_WORK_DEFINE(ks_rx_work, ks_rx_work_fn);

static void ks_queue_frame(const uint8_t *frame, size_t length) {
    struct ks_frame f = {.len = (uint8_t)length};
    memcpy(f.data, frame, length);
    if (k_msgq_put(&ks_rx_msgq, &f, K_NO_WAIT) == 0) {
        k_work_submit(&ks_rx_work);
    }
}

static uint32_t ks_digest(void) {
    uint32_t h = 2166136261u;
    for (uint16_t i = 0; i < ks_count; i++) {
        const uint8_t *p = (const uint8_t *)&ks_table[i];
        for (size_t j = 0; j < offsetof(struct ks_entry, ver); j++) {
            h ^= p[j];
            h *= 16777619u;
        }
    }
    h ^= (uint32_t)ks_count;
    h *= 16777619u;
    return h;
}

static uint8_t ks_build_summary_frame(uint8_t tag, uint8_t type, uint8_t *out) {
    out[0] = tag;
    out[1] = type;
    sys_put_le32(ks_clock, &out[2]);
    sys_put_le16(ks_count, &out[6]);
    sys_put_le32(ks_digest(), &out[8]);
    sys_put_le16(ks_cs_count, &out[12]);
    sys_put_le32(ks_cs_digest(), &out[14]);
    sys_put_le32(ks_km_reset_ver, &out[18]);
    sys_put_le32(ks_cs_reset_ver, &out[22]);
    return KSYNC_SUMMARY_LEN;
}

static bool ks_parse_summary(const uint8_t *d, size_t len, struct ks_summary *s) {
    if (len < KSYNC_SUMMARY_LEN) {
        return false;
    }
    s->clock = sys_get_le32(&d[2]);
    s->km_count = sys_get_le16(&d[6]);
    s->km_digest = sys_get_le32(&d[8]);
    s->cs_count = sys_get_le16(&d[12]);
    s->cs_digest = sys_get_le32(&d[14]);
    s->km_reset_ver = sys_get_le32(&d[18]);
    s->cs_reset_ver = sys_get_le32(&d[22]);
    return true;
}

static bool ks_summary_in_sync(const struct ks_summary *s) {
    return s->km_reset_ver == ks_km_reset_ver && s->cs_reset_ver == ks_cs_reset_ver &&
           s->km_count == ks_count && s->km_digest == ks_digest() &&
           s->cs_count == ks_cs_count && s->cs_digest == ks_cs_digest();
}

static uint8_t ks_build_data_frame(uint8_t tag, uint8_t type, uint8_t idx, uint8_t *out) {
    uint8_t total = (uint8_t)DIV_ROUND_UP(ks_count, KSYNC_PER_FRAME);
    uint8_t n = 0;
    out[0] = tag;
    out[1] = type;
    out[2] = idx;
    out[3] = total;
    for (uint8_t k = 0; k < KSYNC_PER_FRAME; k++) {
        uint16_t at = (uint16_t)idx * KSYNC_PER_FRAME + k;
        if (at >= ks_count) {
            break;
        }
        memcpy(&out[5 + n * sizeof(struct ks_entry)], &ks_table[at], sizeof(struct ks_entry));
        n++;
    }
    out[4] = n;
    return (uint8_t)(5 + n * sizeof(struct ks_entry));
}

/* Merge one remote keymap entry; true when our table content changed. */
static bool ks_merge_remote(const struct ks_entry *r) {
    if (r->layer >= KSYNC_LAYERS || r->pos >= KSYNC_KEYS) {
        return false;
    }
    if (!ks_loaded) {
        ks_load();
    }
    bool changed = false;
    bool write_row = false;
    struct ks_entry e = *r;

    k_mutex_lock(&ks_data_lock, K_FOREVER);
    int idx = ks_find(r->layer, r->pos);
    if (idx >= 0) {
        struct ks_entry *l = &ks_table[idx];
        if (ks_content_equal(l, r)) {
            if (r->ver > l->ver) {
                l->ver = r->ver;
                ks_ver_dirty[r->layer][r->pos / 8] |= (uint8_t)BIT(r->pos % 8);
            }
            if (r->ver > ks_clock) {
                ks_clock = r->ver;
            }
            k_mutex_unlock(&ks_data_lock);
            if (r->ver > 0) {
                ks_schedule_flush(50);
            }
            return false;
        }
        if (l->ver > r->ver) {
            k_mutex_unlock(&ks_data_lock);
            return false;
        }
        if (l->ver == r->ver && ROLE_RELAY) {
            k_mutex_unlock(&ks_data_lock);
            return false; /* tie: the right half is the authority */
        }
        write_row = true;
    } else {
        write_row = true;
    }
    if (write_row) {
        ks_put(&e);
        ks_ver_dirty[e.layer][e.pos / 8] |= (uint8_t)BIT(e.pos % 8);
        if (e.ver > ks_clock) {
            ks_clock = e.ver;
        }
        changed = true;
    }
    k_mutex_unlock(&ks_data_lock);

    if (changed) {
#if ROLE_DONGLE
        if (ks_apply_to_memory(&e)) {
            ks_need_save = true;
        } else {
            /* Unsupported behavior or unchanged live binding: keep the raw row
             * mirrored in NVS so both tables (and digests) stay identical. */
            ks_nvs_write_keymap(e.layer, e.pos, e.behavior_id, e.param1, e.param2);
        }
#else
        ks_nvs_write_keymap(e.layer, e.pos, e.behavior_id, e.param1, e.param2);
#endif
        ks_schedule_flush(50);
    }
    return changed;
}

/* Reassemble a chunked custom-settings stream into `buf`. Returns:
 *   1  record complete in buf/len (record length written to *rec_len)
 *   0  chunk accepted, record still in progress
 *  -1  malformed/out-of-order chunk (caller drops it; peer poll/retry repeats it)
 */
struct ks_cs_asm {
    uint8_t rid;
    uint8_t seq;
    uint8_t nseq;
    uint16_t len;
    uint8_t buf[KSYNC_CS_REC_MAX];
};

static int ks_cs_assemble(struct ks_cs_asm *a, const uint8_t *d, size_t frame_len,
                          uint16_t *rec_len) {
    if (frame_len < 7) {
        return -1;
    }
    uint8_t rid = d[2];
    uint8_t rtotal = d[3];
    uint8_t seq = d[4];
    uint8_t nseq = d[5];
    uint8_t chunk = (uint8_t)(frame_len - 6);
    if (nseq == 0 || rid >= rtotal) {
        return -1;
    }
    if (rid != a->rid) {
        return -1;
    }
    if (seq == 0) {
        a->len = 0;
        a->nseq = nseq;
        a->seq = 0;
    }
    if (seq != a->seq || nseq != a->nseq) {
        return -1;
    }
    if ((uint32_t)a->len + chunk > KSYNC_CS_REC_MAX) {
        return -1;
    }
    memcpy(&a->buf[a->len], &d[6], chunk);
    a->len = (uint16_t)(a->len + chunk);
    if ((uint8_t)(seq + 1) == nseq) {
        *rec_len = a->len;
        a->rid++;
        a->seq = 0;
        a->nseq = 0;
        a->len = 0;
        return 1;
    }
    a->seq = (uint8_t)(seq + 1);
    return 0;
}

#endif /* HAS_NET */

/* ------------------------------------------------------------------------- */
/* Relay (right half slot B, ESB peripheral)                                  */
/* ------------------------------------------------------------------------- */

#if ROLE_RELAY

enum ks_relay_state {
    KR_IDLE,
    KR_WAIT_HELLO,
    KR_SEND_UP,
    KR_WAIT_DN,
};

static enum ks_relay_state kr_state = KR_IDLE;
static uint8_t kr_up_idx;
static uint8_t kr_up_total;
static uint16_t kr_up_cs_frame;
static uint16_t kr_dn_next;
static uint16_t kr_dn_total;
static struct ks_cs_asm kr_dn_cs;
static int64_t kr_deadline;
static bool kr_notify_pending;

static void ks_relay_timer_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(ks_relay_timer, ks_relay_timer_fn);

static void kr_after_round(int idle_ms) {
    kr_state = KR_IDLE;
    if (kr_notify_pending) {
        /* A NOTIFY arrived while we were mid-exchange: start the next hello
         * immediately instead of waiting for the idle poll interval. */
        k_work_reschedule(&ks_relay_timer, K_MSEC(1));
    } else {
        k_work_reschedule(&ks_relay_timer, K_MSEC(idle_ms));
    }
}

static void kr_send_hello(void) {
    uint8_t f[KSYNC_SUMMARY_LEN];
    uint8_t len = ks_build_summary_frame(KSYNC_TAG_UP, KS_UP_HELLO, f);
    (void)esb_link_send(f, len, true);
}

static void kr_reset_dn(void) {
    kr_dn_next = 0;
    kr_dn_total = 0;
    memset(&kr_dn_cs, 0, sizeof(kr_dn_cs));
}

static void ks_relay_timer_fn(struct k_work *work) {
    ARG_UNUSED(work);
    int64_t now = k_uptime_get();
    switch (kr_state) {
    case KR_IDLE:
        kr_notify_pending = false;
        if (!ks_loaded) {
            ks_load();
        }
        kr_send_hello();
        kr_state = KR_WAIT_HELLO;
        kr_deadline = now + 900;
        k_work_reschedule(&ks_relay_timer, K_MSEC(160));
        break;
    case KR_WAIT_HELLO:
        if (now >= kr_deadline) {
            kr_after_round(800);
            break;
        }
        kr_send_hello();
        k_work_reschedule(&ks_relay_timer, K_MSEC(160));
        break;
    case KR_SEND_UP: {
        uint8_t f[KSYNC_FRAME_MAX];
        if (kr_up_idx < kr_up_total) {
            uint8_t len = ks_build_data_frame(KSYNC_TAG_UP, KS_UP_DATA, kr_up_idx, f);
            (void)esb_link_send(f, len, true);
            kr_up_idx++;
            k_work_reschedule(&ks_relay_timer, K_MSEC(12));
        } else {
            int len = ks_cs_build_frame(KSYNC_TAG_UP, KS_UP_CS, kr_up_cs_frame, f);
            if (len > 0) {
                (void)esb_link_send(f, (size_t)len, true);
                kr_up_cs_frame++;
                k_work_reschedule(&ks_relay_timer, K_MSEC(12));
            } else {
                uint8_t slen = ks_build_summary_frame(KSYNC_TAG_UP, KS_UP_END, f);
                (void)esb_link_send(f, slen, true);
                kr_state = KR_WAIT_DN;
                kr_reset_dn();
                kr_deadline = now + 3000;
                k_work_reschedule(&ks_relay_timer, K_MSEC(2));
            }
        }
        break;
    }
    case KR_WAIT_DN: {
        /* 5 bytes: the dongle-side receiver drops frames shorter than 4 bytes
         * and the ack is a 16-bit frame index (keymap + custom chunks). */
        uint8_t f[5] = {KSYNC_TAG_UP, KS_UP_POLL, 0, 0, 0};
        sys_put_le16(kr_dn_next, &f[2]);
        (void)esb_link_send(f, sizeof(f), true);
        if (now >= kr_deadline) {
            LOG_WRN("2.4G sync timed out waiting for dongle rows");
            kr_after_round(800);
            break;
        }
        k_work_reschedule(&ks_relay_timer, K_MSEC(12));
        break;
    }
    default:
        kr_after_round(800);
        break;
    }
}

void esb_keymap_sync_rx(const uint8_t *frame, uint8_t length) {
    if (length < 4 || length > KSYNC_FRAME_MAX || frame[0] != KSYNC_TAG_DN) {
        return;
    }
    ks_queue_frame(frame, length);
}

static void ks_rx_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    struct ks_frame frame;
    while (k_msgq_get(&ks_rx_msgq, &frame, K_NO_WAIT) == 0) {
        if (frame.len < 4 || frame.data[0] != KSYNC_TAG_DN) {
            continue;
        }
        const uint8_t *d = frame.data;
        switch (d[1]) {
        case KS_DN_DONE: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            if (kr_state == KR_WAIT_HELLO && ks_summary_in_sync(&s)) {
                kr_after_round(800);
            }
            break;
        }
        case KS_DN_RESET: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            uint8_t f[KSYNC_SUMMARY_LEN];
            uint8_t len = ks_build_summary_frame(KSYNC_TAG_UP, KS_UP_ACK, f);
            (void)esb_link_send(f, len, true);
            kr_state = KR_IDLE;
            kr_after_round(100);
            break;
        }
        case KS_DN_NOTIFY: {
            kr_notify_pending = true;
            if (kr_state == KR_IDLE) {
                k_work_reschedule(&ks_relay_timer, K_MSEC(1));
            } else if (kr_state == KR_WAIT_HELLO) {
                kr_state = KR_IDLE;
                k_work_reschedule(&ks_relay_timer, K_MSEC(1));
            }
            /* Mid-exchange: kr_after_round() starts the next round right away. */
            break;
        }
        case KS_DN_REQ: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            kr_up_idx = 0;
            kr_up_total = (uint8_t)DIV_ROUND_UP(ks_count, KSYNC_PER_FRAME);
            kr_up_cs_frame = 0;
            kr_state = KR_SEND_UP;
            k_work_reschedule(&ks_relay_timer, K_MSEC(1));
            break;
        }
        case KS_DN_SEND:
        case KS_DN_SEND_CS: {
            /* Dongle sends rows only; relay just polls and merges them. */
            kr_reset_dn();
            kr_state = KR_WAIT_DN;
            kr_deadline = k_uptime_get() + 3000;
            k_work_reschedule(&ks_relay_timer, K_MSEC(2));
            break;
        }
        case KS_DN_DATA: {
            if (frame.len < 5 || kr_state != KR_WAIT_DN) {
                break;
            }
            uint8_t idx = d[2];
            uint8_t total = d[3];
            uint8_t n = d[4];
            if (n > KSYNC_PER_FRAME || frame.len < (uint8_t)(5 + n * sizeof(struct ks_entry))) {
                break;
            }
            if ((uint16_t)idx != kr_dn_next) {
                break; /* stale/duplicate frame: next poll re-requests the same idx */
            }
            if (kr_dn_total == 0) {
                kr_dn_total = total;
            } else if (total != kr_dn_total) {
                break;
            }
            for (uint8_t i = 0; i < n; i++) {
                struct ks_entry e;
                memcpy(&e, &d[5 + i * sizeof(struct ks_entry)], sizeof(e));
                (void)ks_merge_remote(&e);
            }
            kr_dn_next++;
            kr_deadline = k_uptime_get() + 3000;
            ks_persist_clock();
            break;
        }
        case KS_DN_CS: {
            if (kr_state != KR_WAIT_DN) {
                break;
            }
            uint16_t rec_len = 0;
            int res = ks_cs_assemble(&kr_dn_cs, d, frame.len, &rec_len);
            if (res < 0) {
                break;
            }
            if (res == 1) {
                struct ks_cs_rec_view v;
                if (ks_cs_parse_record(kr_dn_cs.buf, rec_len, &v)) {
                    (void)ks_cs_merge_remote(&v);
                }
            }
            kr_dn_next++;
            kr_deadline = k_uptime_get() + 3000;
            ks_persist_clock();
            break;
        }
        case KS_DN_END: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            if (kr_state == KR_WAIT_DN) {
                bool synced = ks_summary_in_sync(&s);
                uint8_t f[KSYNC_SUMMARY_LEN];
                uint8_t len = ks_build_summary_frame(KSYNC_TAG_UP, KS_UP_ACK, f);
                (void)esb_link_send(f, len, true);
                if (synced) {
                    kr_after_round(800);
                } else {
                    /* Both sides still differ (e.g. both edited offline):
                     * tell the dongle via ACK and start a fresh hello right away. */
                    kr_notify_pending = false;
                    k_work_reschedule(&ks_relay_timer, K_MSEC(5));
                    kr_state = KR_IDLE;
                }
            }
            break;
        }
        default:
            break;
        }
    }
}

#endif /* ROLE_RELAY */

/* ------------------------------------------------------------------------- */
/* Dongle (ESB central, replica)                                              */
/* ------------------------------------------------------------------------- */

#if ROLE_DONGLE

enum ks_dongle_state {
    KD_IDLE,
    KD_W_UP,
    KD_SEND_DN,
    KD_RESET_SENT,
};

static enum ks_dongle_state kd_state = KD_IDLE;
static uint16_t kd_expect_count;
static uint16_t kd_expect_cs_count;
static uint8_t kd_expect_total;
static uint8_t kd_seen[DIV_ROUND_UP(KSYNC_FRAMES_MAX, 8)];
static uint8_t kd_recv;
static struct ks_cs_asm kd_cs;
static bool kd_send_none;
static bool kd_send_cs_only;

static void kd_timeout_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(kd_timeout, kd_timeout_fn);
static void kd_notify_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(kd_notify_work, kd_notify_work_fn);

static void kd_stage(const uint8_t *frame, uint8_t len) {
    (void)esb_link_stage_reply(CONFIG_ZMK_KEYMAP_SYNC_DYA_RIGHT_PIPE, frame, len);
}

static bool kd_summary_peer_equal(const struct ks_summary *a, const struct ks_summary *b) {
    return a->km_reset_ver == b->km_reset_ver && a->cs_reset_ver == b->cs_reset_ver &&
           a->km_count == b->km_count && a->km_digest == b->km_digest &&
           a->cs_count == b->cs_count && a->cs_digest == b->cs_digest;
}

static void kd_schedule_notify(void) {
    k_work_reschedule(&kd_notify_work, K_MSEC(80));
}

/* Keep nudging the relay while local edits are not yet confirmed converged.
 * Staging one NOTIFY from the idle poll is enough because the relay re-sends
 * HELLO and the round itself proves convergence; if a NOTIFY is lost or the
 * relay was mid-exchange we retry until the dirty mask clears. */
static void kd_notify_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    k_mutex_lock(&ks_data_lock, K_FOREVER);
    bool dirty = kd_dirty != 0;
    k_mutex_unlock(&ks_data_lock);
    if (!dirty) {
        return;
    }
    if (kd_state == KD_IDLE) {
        uint8_t f[4] = {KSYNC_TAG_DN, KSYNC_DN_NOTIFY, 0, 0};
        (void)esb_link_stage_reply(CONFIG_ZMK_KEYMAP_SYNC_DYA_RIGHT_PIPE, f, sizeof(f));
        k_work_reschedule(&kd_notify_work, K_MSEC(300));
    } else {
        k_work_reschedule(&kd_notify_work, K_MSEC(100));
    }
}

static void kd_reset_rx(void) {
    memset(kd_seen, 0, sizeof(kd_seen));
    kd_recv = 0;
    memset(&kd_cs, 0, sizeof(kd_cs));
}

static void kd_send_req(void) {
    uint8_t f[KSYNC_SUMMARY_LEN];
    uint8_t len = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_REQ, f);
    kd_stage(f, len);
}

static void kd_timeout_fn(struct k_work *work) {
    ARG_UNUSED(work);
    if (kd_state == KD_W_UP) {
        /* Partial rows may already have been mirrored into NVS: apply them to
         * RAM before asking the relay to resend its whole table. */
        ks_flush_cs_reload();
        ks_flush_save();
        kd_reset_rx();
        kd_send_req();
        k_work_reschedule(&kd_timeout, K_MSEC(900));
    } else {
        if (kd_state == KD_SEND_DN) {
            ks_flush_cs_reload();
            ks_flush_save();
        }
        kd_state = KD_IDLE;
        kd_send_none = false;
        kd_send_cs_only = false;
        kd_schedule_notify();
    }
}

bool esb_keymap_sync_uplink(uint8_t pipe, const uint8_t *frame, size_t length) {
    if (length < 2 || frame[0] != KSYNC_TAG_UP) {
        return false;
    }
    if (pipe != CONFIG_ZMK_KEYMAP_SYNC_DYA_RIGHT_PIPE) {
        return true; /* consumed, only the right half carries the sync tables */
    }
    if (length < 4 || length > KSYNC_FRAME_MAX) {
        return true;
    }
    ks_queue_frame(frame, length);
    return true;
}

static void ks_rx_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    struct ks_frame frame;
    while (k_msgq_get(&ks_rx_msgq, &frame, K_NO_WAIT) == 0) {
        if (frame.len < 4 || frame.data[0] != KSYNC_TAG_UP) {
            continue;
        }
        if (!ks_loaded) {
            ks_load();
        }
        const uint8_t *d = frame.data;
        switch (d[1]) {
        case KS_UP_HELLO: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            /* Apply anything left over from an aborted earlier exchange. */
            ks_flush_cs_reload();
            ks_flush_save();
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            uint8_t f[KSYNC_SUMMARY_LEN];
            if (ks_km_reset_ver > s.km_reset_ver || ks_cs_reset_ver > s.cs_reset_ver) {
                /* Our reset generation is newer: tell the relay to wipe its
                 * keymap / macro-combo mirrors instead of exchanging rows. */
                kd_state = KD_RESET_SENT;
                k_work_reschedule(&kd_timeout, K_MSEC(1500));
                uint8_t len = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_RESET, f);
                kd_stage(f, len);
                break;
            }
            if (ks_summary_in_sync(&s)) {
                kd_state = KD_IDLE;
                kd_send_none = false;
                kd_send_cs_only = false;
                k_mutex_lock(&ks_data_lock, K_FOREVER);
                kd_dirty = 0;
                kd_synced_summary = s;
                kd_synced_valid = true;
                k_mutex_unlock(&ks_data_lock);
                uint8_t len = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_DONE, f);
                kd_stage(f, len);
                break;
            }
            uint8_t dirty;
            bool cached;
            struct ks_summary cached_s;
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            dirty = kd_dirty;
            cached = kd_synced_valid;
            cached_s = kd_synced_summary;
            k_mutex_unlock(&ks_data_lock);
            if (dirty != 0 && cached && kd_summary_peer_equal(&cached_s, &s)) {
                /* Relay has not changed since we last converged: skip asking
                 * for its table and just push our rows (CS-only when only
                 * macro/combo rows changed). */
                kd_send_none = false;
                kd_send_cs_only = (dirty & KD_DIRTY_KM) == 0;
                kd_state = KD_SEND_DN;
                k_work_reschedule(&kd_timeout, K_MSEC(2000));
                uint8_t type = kd_send_cs_only ? KS_DN_SEND_CS : KS_DN_SEND;
                uint8_t len = ks_build_summary_frame(KSYNC_TAG_DN, type, f);
                kd_stage(f, len);
                break;
            }
            kd_expect_count = s.km_count;
            kd_expect_total = (uint8_t)DIV_ROUND_UP(s.km_count, KSYNC_PER_FRAME);
            kd_expect_cs_count = s.cs_count;
            kd_reset_rx();
            kd_send_none = false;
            kd_send_cs_only = false;
            kd_state = KD_W_UP;
            k_work_reschedule(&kd_timeout, K_MSEC(900));
            uint8_t len = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_REQ, f);
            kd_stage(f, len);
            break;
        }
        case KS_UP_DATA: {
            if (frame.len < 5 || kd_state != KD_W_UP) {
                break;
            }
            uint8_t idx = d[2];
            uint8_t total = d[3];
            uint8_t n = d[4];
            if (n > KSYNC_PER_FRAME || frame.len < (uint8_t)(5 + n * sizeof(struct ks_entry))) {
                break;
            }
            if (total != kd_expect_total || idx >= total ||
                (kd_seen[idx / 8] & BIT(idx % 8)) != 0) {
                break;
            }
            for (uint8_t i = 0; i < n; i++) {
                struct ks_entry e;
                memcpy(&e, &d[5 + i * sizeof(struct ks_entry)], sizeof(e));
                (void)ks_merge_remote(&e);
            }
            ks_persist_clock();
            kd_seen[idx / 8] |= BIT(idx % 8);
            kd_recv++;
            k_work_reschedule(&kd_timeout, K_MSEC(900));
            break;
        }
        case KS_UP_CS: {
            if (kd_state != KD_W_UP) {
                break;
            }
            /* rtotal is the relay's table size announced in HELLO, not our
             * local count (which changes as remote rows are merged). */
            if (frame.len < 7 || d[3] != (uint8_t)kd_expect_cs_count) {
                break;
            }
            uint16_t rec_len = 0;
            int res = ks_cs_assemble(&kd_cs, d, frame.len, &rec_len);
            if (res < 0) {
                break;
            }
            if (res == 1) {
                struct ks_cs_rec_view v;
                if (ks_cs_parse_record(kd_cs.buf, rec_len, &v)) {
                    (void)ks_cs_merge_remote(&v);
                }
            }
            k_work_reschedule(&kd_timeout, K_MSEC(900));
            break;
        }
        case KS_UP_END: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            if (kd_state == KD_W_UP && kd_recv >= kd_expect_total &&
                kd_cs.rid >= kd_expect_cs_count) {
                ks_flush_cs_reload();
                ks_flush_save();
                kd_send_none = false;
                kd_send_cs_only = false;
                if (ks_summary_in_sync(&s)) {
                    /* Relay already has every row we have. */
                    kd_send_none = true;
                    k_mutex_lock(&ks_data_lock, K_FOREVER);
                    kd_dirty = 0;
                    kd_synced_summary = s;
                    kd_synced_valid = true;
                    k_mutex_unlock(&ks_data_lock);
                }
                kd_state = KD_SEND_DN;
                k_work_reschedule(&kd_timeout, K_MSEC(2000));
            }
            break;
        }
        case KS_UP_POLL: {
            if (frame.len < 5 || kd_state != KD_SEND_DN) {
                break;
            }
            uint16_t ack = sys_get_le16(&d[2]);
            uint16_t km_total = (uint16_t)DIV_ROUND_UP(ks_count, KSYNC_PER_FRAME);
            uint8_t f[KSYNC_FRAME_MAX];
            k_work_reschedule(&kd_timeout, K_MSEC(2000));
            if (kd_send_none) {
                uint8_t slen = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_END, f);
                kd_stage(f, slen);
            } else if (kd_send_cs_only) {
                int len = ks_cs_build_frame(KSYNC_TAG_DN, KS_DN_CS, ack, f);
                if (len > 0) {
                    kd_stage(f, (uint8_t)len);
                } else {
                    uint8_t slen = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_END, f);
                    kd_stage(f, slen);
                }
            } else if (ack < km_total) {
                uint8_t len = ks_build_data_frame(KSYNC_TAG_DN, KS_DN_DATA, (uint8_t)ack, f);
                kd_stage(f, len);
            } else {
                uint16_t cidx = (uint16_t)(ack - km_total);
                int len = ks_cs_build_frame(KSYNC_TAG_DN, KS_DN_CS, cidx, f);
                if (len > 0) {
                    kd_stage(f, (uint8_t)len);
                } else {
                    uint8_t slen = ks_build_summary_frame(KSYNC_TAG_DN, KS_DN_END, f);
                    kd_stage(f, slen);
                }
            }
            break;
        }
        case KS_UP_ACK: {
            struct ks_summary s;
            if (!ks_parse_summary(d, frame.len, &s)) {
                break;
            }
            ks_apply_peer_resets(&s);
            if (s.clock > ks_clock) {
                ks_clock = s.clock;
            }
            ks_persist_clock();
            k_mutex_lock(&ks_data_lock, K_FOREVER);
            if (ks_summary_in_sync(&s)) {
                kd_dirty = 0;
                kd_synced_summary = s;
                kd_synced_valid = true;
            } else {
                kd_synced_valid = false;
            }
            k_mutex_unlock(&ks_data_lock);
            /* Whether or not the digest matched, either both sides are converged
             * or the next hello round repeats the exchange. */
            kd_state = KD_IDLE;
            kd_send_none = false;
            kd_send_cs_only = false;
            kd_schedule_notify();
            break;
        }
        default:
            break;
        }
    }
}
#endif /* ROLE_DONGLE */

/* ------------------------------------------------------------------------- */
/* Init                                                                       */
/* ------------------------------------------------------------------------- */

static void ks_init_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    ks_load();
#if ROLE_RELAY
    k_work_reschedule(&ks_relay_timer, K_MSEC(700));
#endif
}

static K_WORK_DELAYABLE_DEFINE(ks_init_work, ks_init_work_fn);

static int ks_init(void) {
    /* Run after main() has called settings_subsys_init()/settings_load(). */
    k_work_reschedule(&ks_init_work, K_MSEC(700));
    return 0;
}

SYS_INIT(ks_init, APPLICATION, 99);
