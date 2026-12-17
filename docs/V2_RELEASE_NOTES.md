# Dactyl Pro-ball 三模 v2 原始切换键版（16 宏）— 2026-12-17

在 v2（2026-12-17_v2）基础上**仅把双镜像切换键恢复到原始位置**，其余功能与 v2 完全相同（含三模改键/宏/组合键同步、重置同步、屏幕按键 16 ms 刷新、单 CDC 串口等）；
本版把运行时宏数量上限从 8 提升到 **16 个**，共享池 1024 → **2048 B**，并扩容同步表以覆盖 16 个宏。

## 切换键位置（恢复原始）

| 模式 | 左手（本地坐标） | 右手（本地坐标） | 对应物理键（Layer 0） |
|---|---|---|---|
| 蓝牙 | RC(0,0)+RC(0,1) | RC(0,5)+RC(0,4) | 左手 **Esc + 1**；右手 **- + 0** |
| 2.4G | RC(1,0)+RC(1,1) | RC(1,5)+RC(1,4) | 左手 **Tab + Q**；右手 **= + P** |

两键同时按住 1 s 切换，单键短按仍是原功能（Esc/1/Tab/Q 等）。

## 刷机文件（只用下面三个）

| 文件 | 用途 | 大小 | MD5 |
|---|---|---|---|
| `Dactyl_Pro-ball_right_dual.uf2` | 右手（A 槽蓝牙/有线 + B 槽 2.4G 转接） | 1,107,968 B | `b83ee7562662affca0a875860a3e4426` |
| `Dactyl_Pro-ball_left_dual.uf2` | 左手（A 槽蓝牙/有线 + B 槽 2.4G 从机） | 1,065,984 B | `1eed71223f0e2d12886315290dbc3f19` |
| `esb_dongle_lcd.uf2` | 2.4G 接收器（Prospector LCD） | 1,213,440 B | `e074f7d61bd4ca2e123153d519fab60a` |
| `source_snapshot.tar.gz` | 对应源码（config / modules / tools / build 脚本及改动的 dependencies 文件） | 1,061,438 B | — |

**铁律**：双手只刷 `*_dual.uf2`，不单刷槽位镜像。左手固件未改动，MD5 与之前相同（未重编）；右手与接收器已按 16 宏重编。

## 相对 v2 原存档的差异

- 16 宏：`CONFIG_ZMK_RUNTIME_MACRO_COUNT=16`、`CONFIG_ZMK_RUNTIME_MACRO_POOL_BYTES=2048`（右手 A 槽与接收器；右手 24G 独立 shield 同步配置）；同步模块 `KSYNC_CS_ENTRIES=64`、`KSYNC_CS_ARENA_BYTES=4096` 以容纳 16 宏 + 组合键的全部自定义设置记录。

- `build-local.sh`：`LEFT_KEYS` / `RIGHT_KEYS` 行号恢复为 BLE=第 0 行、2.4G=第 1 行（列不变：左手 0/1，右手 5/4）
- `modules/mode-switch-dya/Kconfig`：`CHARYBDIS_DUAL_*_KEY_*_ROW` 默认值恢复为 0 / 0 / 1 / 1
- `modules/mode-switch-dya/src/dual_switch.c`：切换槽位前调用 `zmk_keymap_sync_flush_now()` 增加 `#if defined(CONFIG_ZMK_KEYMAP_SYNC_DYA)` 保护。左手为 split peripheral，不编译 keymap.c 也没有同步模块，原先无条件调用会导致左手链接失败；右手（已启用同步）行为不变。
- 其余 v2 内容（sync 模块、`0xFE/0xFD` 侧信道、共享 NVS_A、屏幕 16 ms 刷新、重置修复、Tap Dance 清理等）不变。

## 已知边界

- 宏仍受共享池约束：16 个宏的名字+宏体总计不超过 2048 B（`macro/` 前缀 6 B + NUL 1 B 也计入），单个宏体上限仍为 256 B；池满时 DYA 报 pool full，需要删减或缩小其他宏。
- v2 原存档（`firmware/releases/2026-12-17_v2/`）仍保留切换键下移一行的版本，两者仅坐标不同，不要混刷左右手版本。
- 升级本版不会清 NVS；左右手都刷本版后，首次 2.4G 会话会自动对账历史键位/宏/组合键。
- 仅刷右手或仅刷左手会出现两边切换键坐标不一致（一边第 0/1 行、一边第 1/2 行），务必左右手同时刷本文件夹的 dual 包。
