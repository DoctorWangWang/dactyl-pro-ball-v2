# Copyright 2026 Roman Kuzmitskii (@damex)
# SPDX-License-Identifier: MIT
message( "444g44 ==== CONFIG_ZMK_SPLIT_ESB is ${CONFIG_ZMK_SPLIT_ESB}")
if(CONFIG_ZMK_SPLIT_ESB)
  zephyr_include_directories(include)
  # src 也导出：接收器侧的显示桥接（esb-dongle-dya/status_bridge.c）要读 esb_link.h 的
  # RSSI 接口，该头文件在 src 下，原本只有模块内部可见。
  zephyr_include_directories(src)
  zephyr_library()
  zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
  message( "bbbbbb ==== ${APPLICATION_SOURCE_DIR}")
  zephyr_library_compile_options(
      -Werror
      -Wextra
      -Wshadow
      -Wformat=2
      -Wlogical-op
      -Wduplicated-cond
      -Wmissing-prototypes
      -Wjump-misses-init
      -Wwrite-strings
      -Winit-self
      -Wold-style-definition
      -fanalyzer
      -Wno-error=unused-function
      -Wno-error=unused-const-variable
      -Wno-error=unused-parameter  # 把 unused-parameter 从错误降级为警告
      -Wno-error=missing-prototypes
      -Wno-error=unused-variable
  )
  zephyr_library_sources(src/esb_keepalive.c)
  zephyr_library_sources(src/esb_link.c)
  zephyr_library_sources(src/esb_wire.c)
  zephyr_library_sources(src/hop/hop.c)
  zephyr_library_sources(src/hop/hop_policy.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SLEEP              src/esb_sleep.c)
  message( "999999 central ${CONFIG_ZMK_SPLIT_ROLE_CENTRAL}")
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/central.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/esb_split_rx.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/esb_hid_direct.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_ESB_HID           src/esb_hid_tx.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/esb_link_central.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/esb_sync_stub.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/hop/hop_central.c)
  zephyr_library_sources_ifdef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL  src/esb_peripheral_changed.c)
  zephyr_library_sources_ifndef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL src/esb_batch.c)
  zephyr_library_sources_ifndef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL src/esb_link_peripheral.c)
  zephyr_library_sources_ifndef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL src/hop/hop_peripheral.c)
  message( "999999 peripheral taking work..")
  zephyr_library_sources_ifndef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL src/peripheral.c)
  # 窄带下行（ACK payload）的默认接收实现，必须与 peripheral.c 分开编译，
  # 否则 weak 会被内联、强符号（rgb-effects-dya）覆盖不进来。
  zephyr_library_sources_ifndef(CONFIG_ZMK_SPLIT_ROLE_CENTRAL src/esb_small_reply.c)
  # if(NOT CONFIG_ZMK_SPLIT_ROLE_CENTRAL AND CONFIG_SETTINGS)
    zephyr_library_sources(src/esb_config.c)
  # endif()
endif()
