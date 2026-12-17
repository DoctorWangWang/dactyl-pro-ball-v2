/* SPDX-License-Identifier: MIT
 *
 * 双镜像 flash 布局（nice!nano，Adafruit nRF52 无 SoftDevice bootloader：
 * 应用入口 0x1000，bootloader 0xf4000）。
 *
 * 模式 0 = slot A（蓝牙直连 / split central）
 * 模式 1 = slot B（2.4G ESB / split peripheral）
 */
#pragma once

#define CHARYBDIS_SELECTOR_START 0x1000
#define CHARYBDIS_SELECTOR_META  0x1f00   /* 描述表，落在 selector 的 4KB 区末尾 */
#define CHARYBDIS_MODE_JOURNAL   0x2000   /* 4KB 页，追加式模式记录 */
#define CHARYBDIS_SLOT_A_START   0x3000
#define CHARYBDIS_SLOT_A_LIMIT   0x6e000  /* 428 KB */
#define CHARYBDIS_SLOT_B_START   0x6e000
#define CHARYBDIS_SLOT_B_LIMIT   0x8e000  /* 128 KB */
#define CHARYBDIS_SLOT_B_NVS     0x8e000  /* 32 KB -> 0x96000 */
#define CHARYBDIS_SLOT_A_NVS     0x96000  /* 32 KB -> 0x9e000 */
#define CHARYBDIS_BL_START       0xf4000
#define CHARYBDIS_PAGE_SIZE      0x1000

#define CHARYBDIS_META_MAGIC     0x43484244u /* "CHBD" */
#define CHARYBDIS_MODE_MAGIC     0x43484a4cu /* "CHJL" */
