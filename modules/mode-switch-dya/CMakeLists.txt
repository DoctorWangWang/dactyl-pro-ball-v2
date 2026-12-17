# 用 target_sources(app ...) 而不是独立 library：源文件继承 app target 的
# include 路径，能拿到 ZMK 头文件。policy.h/layout.h 在 tools/dualboot 下。
if(CONFIG_CHARYBDIS_DUAL)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../tools/dualboot)
    target_sources(app PRIVATE src/dual_switch.c)
endif()
