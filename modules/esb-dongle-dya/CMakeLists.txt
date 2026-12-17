zephyr_library()
zephyr_library_sources_ifdef(CONFIG_ZMK_ESB_DONGLE src/esb_dongle.c)

# 桥接文件要 include ZMK/ESB 头文件，必须走 app 目标（zephyr_library 不继承这些路径）
if(CONFIG_ZMK_ESB_STATUS_BRIDGE)
    target_sources(app PRIVATE src/status_bridge.c)
endif()

# 息屏逻辑同样要 ZMK 的事件头文件，走 app 目标
if(CONFIG_ZMK_ESB_SCREEN_IDLE)
    target_sources(app PRIVATE src/screen_idle.c)
endif()
