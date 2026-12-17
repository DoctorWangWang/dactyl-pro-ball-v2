#!/usr/bin/env bash
# 本地 Docker 编译 64key-3610（ZMK main+dya / Zephyr 4.1），不依赖 GitHub Actions
# 用法:
#   ./build-local.sh            # 全部（right + left + reset 双手复位）
#   ./build-local.sh right      # 只编右手（central，含轨迹球）
#   ./build-local.sh right_periph  # 右手 peripheral（配合 dongle 接收器）
#   ./build-local.sh left       # 只编左手（peripheral）
#   ./build-local.sh reset      # 左右手复位固件（完整固件 + 启动擦除 settings）
#   ./build-local.sh reset_std  # 官方精简 settings_reset shield
#   ./build-local.sh norgb      # 不带 RGB：右手+左手（关闭 RGB 模块/WS2812 驱动）
# 产物输出到 ./firmware/*.uf2
#
# 默认启用 snippet:
#   nrf52840-nosd       no-SoftDevice bootloader（Adafruit nRF52，应用从 0x1000 启动）
#   studio-rpc-usb-uart 仅右手，ZMK Studio USB CDC-ACM
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE="${ZMK_IMAGE:-zmkfirmware/zmk-dev-arm:4.1-branch}"
OUT="$ROOT/firmware"
TARGET="${1:-all}"
export MSYS_NO_PATHCONV=1

mkdir -p "$OUT"

ESB_MODULES='/workdir/modules/zmk-feature-split-esb;/workdir/modules/keymap-sync-dya;/workdir/modules/prospector-zmk-module;/workdir/modules/rgb-effects-dya;/workdir/modules/factory-reset-dya;/workdir/modules/dongle-led-dya;/workdir/modules/board-eyelash-dya;/workdir/modules/esb-dongle-dya;/workdir/modules/mode-switch-dya;/workdir/modules/deep-idle-dya;/workdir/dependencies/nrf;/workdir/dependencies/nrfxlib'

# 接收器 + 主题模块（display-themes）：主题/配色/DYA 设置
THEME_MODULES="$ESB_MODULES;/workdir/modules/display-themes"
THEME_CMAKE="-DCONFIG_ZMK_STUDIO=y -DCONFIG_ZMK_STUDIO_RPC=y -DCONFIG_PROSPECTOR_DISPLAY_LOG_PAGE=n -DCONFIG_ZMK_WATCHDOG=n -DCONFIG_ZMK_ESB_STATUS_BRIDGE=y -DCONFIG_ZMK_PROSPECTOR_SCANNER_ORIGINAL=y -DCONFIG_ZMK_PROSPECTOR_DYA_SETTINGS=y"

build() {
    local name="$1" shield="$2" snippets="${3:-}" extra="${4:-}" board="${5:-nice_nano//zmk}" \
        mods="${6:-/workdir/modules/keymap-sync-dya;/workdir/modules/rgb-effects-dya;/workdir/modules/factory-reset-dya;/workdir/modules/dongle-led-dya;/workdir/modules/board-eyelash-dya;/workdir/modules/mode-switch-dya;/workdir/modules/deep-idle-dya}"
    local sflags=""
    for s in $snippets; do sflags="$sflags -S $s"; done
    echo ">> 编译 $name (shield=$shield board=$board${snippets:+, snippet=$snippets})"
    docker run --rm --name "zmk-build-$name" \
        -v "$ROOT:/workdir" -w /workdir "$IMAGE" bash -lc "
            git config --global --add safe.directory '*'
            west zephyr-export >/dev/null 2>&1
            west build -p always -d build/$name -b \"$board\" dependencies/zmk/app $sflags -- \
                -DSHIELD=\"$shield\" -DZMK_CONFIG=/workdir/config \
                -DZMK_EXTRA_MODULES='$mods' $extra
        "
    cp "build/$name/zephyr/zmk.uf2" "$OUT/$name.uf2"
    echo ">> OK: $OUT/$name.uf2"
}

# 关闭 RGB：模块与 WS2812 驱动都不编译（DT 里的灯带节点保留但无驱动，不耗 FLASH 代码）
NORGB_CMAKE="-DCONFIG_ZMK_RGB_EFFECTS_DYA=n -DCONFIG_ZMK_RGB_EFFECTS_DYA_STUDIO_RPC=n -DCONFIG_WS2812_STRIP_SPI=n"

# 双手复位固件：用真实 shield 编完整固件，只加"启动时擦除整个 settings 分区"。
# 相比官方 settings_reset shield，这样编出来的固件 BLE 栈是打开的，
# 擦除后会重新生成干净的 BLE 身份并重新配对，配对信息残留最少。
RESET_CMAKE="-DCONFIG_ZMK_BLE=y -DCONFIG_ZMK_SETTINGS_RESET_ON_START=y"

reset_both() {
    build reset_charybdis_nano_right charybdis_nano_right "nrf52840-nosd" "$RESET_CMAKE"
    build reset_charybdis_nano_left  charybdis_nano_left  "nrf52840-nosd" "$RESET_CMAKE"
}

# 双镜像切换改成「双键组合同时按住 1s」，恢复原始位置（第一/第二行）：
#   左手  BLE = RC(0,0)+RC(0,1)   2.4G = RC(1,0)+RC(1,1)   （本地坐标）
#   右手  镜像到最右两列：BLE = RC(0,5)+RC(0,4)  2.4G = RC(1,5)+RC(1,4)
#         右手本地列 0..5 经 transform 的 col-offset=6 映射到全局列 6..11。
# 单独按其中一个键仍然是 Esc/1/Tab/Q，只有两键同时按住满 1s 才切换。
LEFT_KEYS="-DCONFIG_CHARYBDIS_DUAL_BLE_KEY_A_ROW=0 -DCONFIG_CHARYBDIS_DUAL_BLE_KEY_A_COL=0 -DCONFIG_CHARYBDIS_DUAL_BLE_KEY_B_ROW=0 -DCONFIG_CHARYBDIS_DUAL_BLE_KEY_B_COL=1 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_A_ROW=1 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_A_COL=0 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_B_ROW=1 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_B_COL=1"
RIGHT_KEYS="-DCONFIG_CHARYBDIS_DUAL_BLE_KEY_A_ROW=0 -DCONFIG_CHARYBDIS_DUAL_BLE_KEY_A_COL=5 -DCONFIG_CHARYBDIS_DUAL_BLE_KEY_B_ROW=0 -DCONFIG_CHARYBDIS_DUAL_BLE_KEY_B_COL=4 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_A_ROW=1 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_A_COL=5 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_B_ROW=1 -DCONFIG_CHARYBDIS_DUAL_2G_KEY_B_COL=4"

case "$TARGET" in
    right) build charybdis_nano_right charybdis_nano_right "nrf52840-nosd studio-rpc-usb-uart" ;;
    # 产品名输出的 nosd 单固件（蓝牙分体 + 有线；app@0x1000、storage@0xd4000、bootloader@0xf4000）。
    # 与 right/left 同配置，只是产物/buid 目录用 Dactyl_Pro-ball 名字。
    single_right) build Dactyl_Pro-ball_right charybdis_nano_right "nrf52840-nosd studio-rpc-usb-uart" ;;
    single_left)  build Dactyl_Pro-ball_left  charybdis_nano_left  "nrf52840-nosd" ;;
    # 右手作为 peripheral：配合 dongle 使用，不再自己当 central
    right_periph)
        # 右手作为 split peripheral：独立 shield（不设 central），配置见
        # charybdis_nano_right_p.conf
        build charybdis_nano_right_periph charybdis_nano_right_p "nrf52840-nosd"
        ;;
    # 调试用：右手单固件 + USB CDC 日志（排查 split 连不上）
    right_dbg)
        build right_dbg charybdis_nano_right "nrf52840-nosd studio-rpc-usb-uart" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/debug/dbg_console.overlay -DEXTRA_CONF_FILE=/workdir/tools/debug/dbg_right.conf"
        ;;
    # 调试用：左手单固件 + USB CDC 日志
    left_dbg)
        build left_dbg charybdis_nano_left "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/debug/dbg_console.overlay -DEXTRA_CONF_FILE=/workdir/tools/debug/dbg_left.conf"
        ;;
    left)  build charybdis_nano_left  charybdis_nano_left  "nrf52840-nosd" ;;
    # 接收器（dongle）：旧方案，xiao_ble 板 + nosd(0x1000) 分区覆盖。
    # 仅在接收器确实是 XIAO + Adafruit nosd bootloader 时可用。
    dongle)
        build charybdis_dongle charybdis_dongle "" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/config/boards/shields/charybdis_dongle/xiao_partition.overlay" \
            "xiao_ble"
        ;;
    # 接收器正式方案：eyelash_nano（Minew MS88SF2 模组，SD 布局 app@0x26000）。
    # 与参考项目 a741725193/zmk-config-offsetkey 的 dongle 同板。
    dongle_el)
        build charybdis_dongle_el charybdis_dongle "" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/config/boards/shields/charybdis_dongle/eyelash_led.overlay" \
            "eyelash_nano"
        ;;
    # 2.4G（ESB）接收器：kblade + 无屏首版，验证链路与 DYA 改键
    esb_dongle)
        build esb_dongle charybdis_nano_dongle "studio-rpc-usb-uart" "" "kblade//zmk" "$ESB_MODULES"
        ;;
    # 2.4G dongle + kblade 彩屏（prospector_ms2），与 zmkesb 现用接收器一致
    esb_dongle_lcd)
        build esb_dongle_lcd "charybdis_nano_dongle prospector_ms2" "studio-rpc-usb-uart" "-DCONFIG_ZMK_STUDIO=y -DCONFIG_ZMK_STUDIO_RPC=y -DCONFIG_PROSPECTOR_DISPLAY_LOG_PAGE=n -DCONFIG_ZMK_WATCHDOG=n -DCONFIG_ZMK_ESB_STATUS_BRIDGE=y" "kblade//zmk" "$ESB_MODULES"
        ;;
    # 接收器 + 13 套主题（prospector display-themes），DYA 里切换
    esb_dongle_theme)
        build esb_dongle_theme "charybdis_nano_dongle prospector_ms2" "studio-rpc-usb-uart" "$THEME_CMAKE" "kblade//zmk" "$THEME_MODULES"
        ;;
    # 三模 A′：dongle 只做 ESB->USB HID 桥，键盘保持 central
    dongle24g)
        build dongle24g "charybdis_dongle24g" "" "" "kblade//zmk" "$ESB_MODULES"
        ;;
    dongle24g_lcd)
        build dongle24g_lcd "charybdis_dongle24g prospector_ms2" "" "" "kblade//zmk" "$ESB_MODULES"
        ;;
    # 三模 A′：右手 ESB central（键位/轨迹球/Studio 全保留）
    right24g)
        build charybdis_nano_right_24g charybdis_nano_right_24g "nrf52840-nosd" "" "nice_nano//zmk" "$ESB_MODULES"
        ;;
    # ===== 双镜像：右手 A=BLE直连central / B=ESB peripheral =====
    right_a)
        build right_a charybdis_nano_right "nrf52840-nosd studio-rpc-usb-uart" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_a.overlay -DCONFIG_CHARYBDIS_DUAL=y -DCONFIG_CHARYBDIS_DUAL_SLOT=0 $RIGHT_KEYS"
        ;;
    right_b)
        build right_b charybdis_nano_right_esb "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_b.overlay -DCONFIG_CHARYBDIS_DUAL=y -DCONFIG_CHARYBDIS_DUAL_SLOT=1 $RIGHT_KEYS" "" "$ESB_MODULES"
        ;;
    # ===== 双镜像：左手 A=BLE peripheral / B=ESB peripheral =====
    # 诊断用：左手 slot A 位置但完全关掉双模钩子（排除钩子影响按键上报）
    left_nodual)
        build left_nodual charybdis_nano_left "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_a.overlay -DCONFIG_CHARYBDIS_DUAL=n"
        ;;
    nodual_pkg_left)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc "
            python3 make_ble_only.py selector.bin /workdir/firmware/left_nodual.uf2 /workdir/firmware/charybdis_nano_left_nodual.uf2
        "
        echo ">> OK: $OUT/charybdis_nano_left_nodual.uf2"
        ;;
    left_a)
        build left_a charybdis_nano_left "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_a.overlay -DCONFIG_CHARYBDIS_DUAL=y -DCONFIG_CHARYBDIS_DUAL_SLOT=0 $LEFT_KEYS"
        ;;
    left_b)
        build left_b charybdis_nano_left_esb "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_b.overlay -DCONFIG_CHARYBDIS_DUAL=y -DCONFIG_CHARYBDIS_DUAL_SLOT=1 $LEFT_KEYS" "" "$ESB_MODULES"
        ;;
    selector)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc "
            CC=/opt/zephyr-sdk-0.16.9/arm-zephyr-eabi/bin/arm-zephyr-eabi-gcc
            OC=/opt/zephyr-sdk-0.16.9/arm-zephyr-eabi/bin/arm-zephyr-eabi-objcopy
            \$CC -mcpu=cortex-m4 -mthumb -Os -std=c11 -nostdlib -nostartfiles \
                -ffreestanding -fno-builtin -T selector.ld -Wl,--gc-sections \
                -o selector.elf selector.c
            \$OC -O binary selector.elf selector.bin
        "
        echo ">> OK: tools/dualboot/selector.bin"
        ;;
    # 打包：selector + slotA + slotB -> 单 UF2（含 CRC 描述表）
    dual)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc "
            python3 package.py selector.bin /workdir/firmware/right_a.uf2 /workdir/firmware/right_b.uf2 /workdir/firmware/Dactyl_Pro-ball_right_dual.uf2
        "
        echo ">> OK: $OUT/Dactyl_Pro-ball_right_dual.uf2"
        ;;
    # 打包左手：selector + slotA + slotB
    dual_left)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc "
            python3 package.py selector.bin /workdir/firmware/left_a.uf2 /workdir/firmware/left_b.uf2 /workdir/firmware/Dactyl_Pro-ball_left_dual.uf2
        "
        echo ">> OK: $OUT/Dactyl_Pro-ball_left_dual.uf2"
        ;;
    # 双镜像复位：storage 覆盖 nvsA+nvsB 连续 64KB，启动即擦
    wipe_left)
        build wipe_charybdis_nano_left charybdis_nano_left "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/wipe.overlay -DCONFIG_ZMK_SETTINGS_RESET_ON_START=y"
        ;;
    wipe_right)
        build wipe_charybdis_nano_right charybdis_nano_right "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/wipe.overlay -DCONFIG_ZMK_SETTINGS_RESET_ON_START=y"
        ;;
    # 轻量配对复位：只清模式页 + 两块 NVS，保留 selector 和 slot A/B。
    # 刷完直接启动（无需重刷 dual 包），左右手通用。换主控后重配对用这个。
    wipe_nvs)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc \
            "python3 blank_nvs.py /workdir/firmware/wipe_nvs.uf2"
        echo ">> OK: $OUT/wipe_nvs.uf2"
        ;;
    # 彻底清洗主控：清 0x2000..0xf4000（双镜像区 + 单固件 NVS 0xd4000），
    # 保留 bootloader 与 0x1000..0x1fff 启动入口。刷完板子停在 UF2 盘，
    # 接着刷 nosd 单固件（或 dual 包）即可。纯数据 UF2，无需编译。
    wipe_all)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc \
            "python3 blank_full.py all /workdir/firmware/wipe_all.uf2"
        echo ">> OK: $OUT/wipe_all.uf2"
        ;;
    # 只清 nosd 单固件的 storage（0xd4000..0xf4000，128KB），不动 app/selector。
    # 已经刷了单固件、只想清 NVS（换主控/重配对/恢复默认键位）时用。
    wipe_storage)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc \
            "python3 blank_full.py storage /workdir/firmware/wipe_storage.uf2"
        echo ">> OK: $OUT/wipe_storage.uf2"
        ;;
    # 双镜像复位：完整固件编在 slot A 位置 + 启动擦设置。
    # storage 走 slot_a.overlay 的 0x96000（= 双镜像蓝牙模式的 NVS），
    # 打包时禁用 slot B，保证刷完只会进 A 并擦掉 Bluetooth bond。
    reset_a_right)
        build reset_a_right charybdis_nano_right "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_a.overlay -DCONFIG_ZMK_SETTINGS_RESET_ON_START=y"
        ;;
    reset_a_left)
        build reset_a_left charybdis_nano_left "nrf52840-nosd" \
            "-DEXTRA_DTC_OVERLAY_FILE=/workdir/tools/dualboot/slot_a.overlay -DCONFIG_ZMK_SETTINGS_RESET_ON_START=y"
        ;;
    reset_pkg)
        docker run --rm -v "$ROOT:/workdir" -w /workdir/tools/dualboot "$IMAGE" bash -lc "
            python3 make_ble_only.py selector.bin /workdir/firmware/reset_a_right.uf2 /workdir/firmware/reset_charybdis_nano_right_dual.uf2
            python3 make_ble_only.py selector.bin /workdir/firmware/reset_a_left.uf2  /workdir/firmware/reset_charybdis_nano_left_dual.uf2
        "
        echo ">> OK: $OUT/reset_charybdis_nano_{right,left}_dual.uf2"
        ;;
    esb_right)
        build charybdis_nano_right_esb charybdis_nano_right_esb "nrf52840-nosd" "" "nice_nano//zmk" "$ESB_MODULES"
        ;;
    esb_left)
        build charybdis_nano_left_esb charybdis_nano_left_esb "nrf52840-nosd" "" "nice_nano//zmk" "$ESB_MODULES"
        ;;
    reset) reset_both ;;
    # 接收器（eyelash/MS88SF2）清 settings：板级自带正确分区，不需要覆盖
    reset_dongle_el)
        build dongle_settings_reset_el settings_reset "" \
            "-DCONFIG_ZMK_FACTORY_RESET_KEY=n -DCONFIG_ZMK_RGB_EFFECTS_DYA=n -DCONFIG_WS2812_STRIP_SPI=n" \
            "eyelash_nano"
        ;;
    # 接收器清 settings：xiao_ble 板 + settings_reset shield，并用 dongle 分区覆盖
    # （app@0x1000 / storage@0xec000）。接收器若换过固件，旧的分体外设地址槽
    # 会被占满，新的左右手永远抢不到槽位（zmk_ble_put_peripheral_addr -> -ENOMEM）。
    reset_dongle)
        build dongle_settings_reset settings_reset "" \
            "-DDTC_OVERLAY_FILE=/workdir/config/boards/shields/charybdis_dongle/dongle_partition.overlay -DCONFIG_ZMK_FACTORY_RESET_KEY=n -DCONFIG_ZMK_RGB_EFFECTS_DYA=n -DCONFIG_WS2812_STRIP_SPI=n" \
            "xiao_ble"
        ;;
    # 官方精简 settings_reset：开机擦除整个 settings 分区，随即可刷正常固件。
    # 换分体角色（直连 BLE <-> dongle）时必须先刷它，否则旧的 BLE 绑定会让
    # 从机走"定向广播"，新的 central（接收器）永远扫不到。
    reset_std)
        build settings_reset settings_reset "nrf52840-nosd" \
            "-DCONFIG_ZMK_FACTORY_RESET_KEY=n -DCONFIG_ZMK_RGB_EFFECTS_DYA=n"
        ;;
    norgb)
        build charybdis_nano_right_norgb charybdis_nano_right "nrf52840-nosd studio-rpc-usb-uart" "$NORGB_CMAKE"
        build charybdis_nano_left_norgb  charybdis_nano_left  "nrf52840-nosd" "$NORGB_CMAKE"
        ;;
    all)
        build charybdis_nano_right charybdis_nano_right "nrf52840-nosd studio-rpc-usb-uart"
        build charybdis_nano_left  charybdis_nano_left  "nrf52840-nosd"
        reset_both
        ;;
    *) echo "未知目标: $TARGET (可选: right|right_periph|left|dongle|dongle_el|reset|reset_std|reset_dongle|reset_dongle_el|norgb|all)"; exit 1 ;;
esac
