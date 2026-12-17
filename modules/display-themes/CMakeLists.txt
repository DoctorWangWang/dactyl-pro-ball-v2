if(CONFIG_ZMK_PROSPECTOR_SCANNER_ORIGINAL)
  set(ms2_src ${ZEPHYR_PROSPECTOR_ZMK_MODULE_MODULE_DIR}/boards/shields/src)
  if(NOT EXISTS "${ms2_src}/s7789_update.h")
    message(FATAL_ERROR "Original ms2 themes require kbladewht/prospector-zmk-module master (37146e4 or compatible)")
  endif()
  # 保留 ms2 的板级/面板/背光/状态桥/NVS/日志页，只替换布局管理器。
  # 本固件只保留三套主题：FIELD / OPERATOR / RADII（其余主题源码不编译）。
  set_source_files_properties(
      ${ms2_src}/prospector_layouts.c ${ms2_src}/field_layout.c
      ${ms2_src}/operator_layout.c ${ms2_src}/radii_layout.c
      TARGET_DIRECTORY app PROPERTIES HEADER_FILE_ONLY ON)
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${ms2_src})
  target_sources(app PRIVATE
      src/connection_icon.c src/connection_icons_20.c
      src/prospector_layouts.c src/field_layout.c
      src/operator_layout.c src/radii_layout.c
      ${CMAKE_CURRENT_SOURCE_DIR}/fonts/impact_16.c
      ${CMAKE_CURRENT_SOURCE_DIR}/fonts/impact_20.c)
  target_sources_ifdef(CONFIG_ZMK_PROSPECTOR_BOOT_ANIMATION app PRIVATE src/boot_animation.c src/boot_title_56.c)
  target_sources_ifdef(CONFIG_ZMK_PROSPECTOR_DYA_SETTINGS app PRIVATE src/dya_settings.c)
endif()

if(CONFIG_ZMK_PROSPECTOR_DYA_SETTINGS AND NOT CONFIG_ZMK_PROSPECTOR_BROADCAST_SCANNER)
  target_sources(app PRIVATE src/dya_battery_bridge.c)
endif()
