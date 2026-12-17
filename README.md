# Dactyl Pro-ball V2 — ZMK 三模固件源码与固件参考

基于 **ZMK（4.1 分支 / Zephyr 4.1）** 的 61 键分体人体工学键盘（Dactyl Pro-ball / Charybdis Nano 形态）V2 版本，集成轨迹球，支持 **蓝牙 / USB 有线 / 2.4G（ESB）** 三模与 **DYA Studio** 在线改键。本仓库是 V2 版本的源码快照，附带预编译固件，供参考、复刻与二次开发。

> 注：本仓库从完整构建工作区导出，不包含 ZMK / Zephyr 等上游依赖的完整源码；自定义模块、配置、构建脚本以及对上游依赖的修改文件均已包含。

## ✨ 主要特性

- **三模连接**：BLE 蓝牙、USB 有线、2.4G ESB（右手双槽 dual 固件：A 槽蓝牙/有线，B 槽 2.4G 转接；2.4G 接收器带 Prospector LCD 屏幕）
- **三模改键同步**：右手为权威源 → 接收器中继 → 对端副本
  - 键位（含层）、宏、组合键、重置键位/重置所有设置全部自动同步
  - Lamport 逻辑时钟判定版本，同版本冲突时以右手为准；约 1 秒内完成对账
  - 轨迹球参数分端保存，不参与同步
- **16 个运行时宏**（共享池 2048 B），单个宏体上限 256 B
- **8 个运行时组合键**
- **36 种灯效**，支持亮度 / 色相 / 速度 / 饱和度调节及灯带供电开关
- **接收器屏幕**：按键显示 16 ms 刷新，支持多层显示与电量查看
- **DYA Studio** 改键：USB 单 CDC 串口连接，在线改键、宏、组合键与轨迹球
- **双键组合切换模式**（两键同时按住 1 秒，单键功能不变）

| 模式 | 左手（Esc + 1） | 左手（Tab + Q） | 右手（- + 0） | 右手（= + P） |
|---|---|---|---|---|
| 双键 | BLE | 2.4G | BLE | 2.4G |

## 📁 目录结构

| 路径 | 说明 |
|---|---|
| `config/` | 键盘 shield 定义（charybdis_nano 系列）、图层与布局、默认 keymap、各角色 `.conf` / `.overlay` |
| `modules/` | 自研及修改的 ZMK 模块：`keymap-sync-dya`（三模改键同步）、`zmk-feature-split-esb`（ESB 链路与侧信道）、`mode-switch-dya`（双镜像切换）、`rgb-effects-dya`（灯效）、`deep-idle-dya`（深度休眠）、`prospector-zmk-module` / `display-themes`（接收器屏幕与主题）、`esb-dongle-dya`、`dongle-led-dya`、`factory-reset-dya`、`board-eyelash-dya` 等 |
| `dependencies/` | 对上游 `zmk` 与 `zmk-feature-custom-settings` 的修改文件（同步钩子、custom-settings 持久化与重载、reset 处理等），构建时需覆盖到对应依赖仓库 |
| `tools/` | `tools/dualboot/` 双镜像打包工具与分区 overlay、`tools/patches/` 上游补丁、调试辅助 |
| `build-local.sh` | 本地 Docker 编译脚本（各目标：`right_a`、`right_b`、`dual`、`left_a`、`left_b`、`dual_left`、`esb_dongle_lcd` 等） |
| `build.yaml` | GitHub Actions / west 构建矩阵参考 |
| `firmware/` | V2 预编译 UF2 固件及 `MD5SUMS.txt` |
| `docs/` | 版本说明 `V2_RELEASE_NOTES.md` |

## 💾 预编译固件（V2 · 16 宏）

| 文件 | 用途 | 大小 | MD5 |
|---|---|---|---|
| `firmware/Dactyl_Pro-ball_right_dual.uf2` | 右手（A 槽蓝牙/有线 + B 槽 2.4G 转接） | 1,107,968 B | `b83ee7562662affca0a875860a3e4426` |
| `firmware/Dactyl_Pro-ball_left_dual.uf2` | 左手（A 槽蓝牙/有线 + B 槽 2.4G 从机） | 1,065,984 B | `1eed71223f0e2d12886315290dbc3f19` |
| `firmware/esb_dongle_lcd.uf2` | 2.4G 接收器（Prospector LCD） | 1,213,440 B | `e074f7d61bd4ca2e123153d519fab60a` |

**刷机须知**

- **铁律**：左右手只刷 `*_dual.uf2`，不要单独刷槽位镜像；左右手必须同时更新到同一版本。
- 接收器直接刷 `esb_dongle_lcd.uf2`。
- 刷入前请核对 `firmware/MD5SUMS.txt`。

## 🔨 编译

1. 准备完整的 ZMK / Zephyr 4.1 west 工作区（依赖列表见 `config/west.yml`、`config/west-dependency.yml`，Docker 镜像 `zmkfirmware/zmk-dev-arm:4.1-branch`）。
2. 将本仓库的 `config/`、`modules/`、`tools/`、`build-local.sh` 放入工作区根目录，并用 `dependencies/` 下的文件覆盖对应的 `dependencies/zmk` 与 `dependencies/zmk-feature-custom-settings`。
3. 使用脚本编译对应目标，例如：

```bash
./build-local.sh right_a        # 右手 A 槽（蓝牙/有线）
./build-local.sh right_b        # 右手 B 槽（2.4G 转接）
./build-local.sh dual           # 打包右手 dual 固件
./build-local.sh left_a         # 左手 A 槽
./build-local.sh left_b         # 左手 B 槽
./build-local.sh dual_left      # 打包左手 dual 固件
./build-local.sh esb_dongle_lcd # 2.4G 接收器（Prospector LCD）
```

产物输出到 `firmware/*.uf2`。脚本中的 `LEFT_KEYS` / `RIGHT_KEYS` 对应本版本切换键恢复为原始位置（BLE = 第 0 行，2.4G = 第 1 行）。

## 📌 版本说明

版本变更与差异见 `docs/V2_RELEASE_NOTES.md`。

- **V2（16 宏，本仓库）**：在三模改键/宏/组合键同步基础上，运行时宏上限提升至 16 个、共享池 2048 B、同步表扩容（`KSYNC_CS_ENTRIES=64`、`KSYNC_CS_ARENA_BYTES=4096`），切换键为原始位置。
- 同步范围：键位、宏、组合键、重置操作；轨迹球设置分端保存。
- 已知边界：宏共享 2048 B 名字+宏体池（含 `macro/` 前缀与结束符），池满时 DYA 提示 pool full；单个宏体上限 256 B。

## 📄 许可与致谢

- 本项目新增与修改部分采用 MIT 许可，见 `LICENSE`。
- 本项目基于 [ZMK Firmware](https://zmk.dev)（MIT）、[Zephyr](https://zephyrproject.org) 及 Cormoran DYA 系列模块（`zmk-feature-custom-settings`、`zmk-feature-runtime-macro` 等）与 Prospector 等开源项目；相关模块保留其原有许可与版权声明，详见各模块目录内 `LICENSE`。
- DYA Studio：<https://studio.dya.cormoran.works>
