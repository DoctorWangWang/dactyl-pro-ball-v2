zephyr_include_directories(include)

if(CONFIG_ZMK_RGB_EFFECTS_DYA)
    target_sources(app PRIVATE src/rgb_effects.c src/behaviors/behavior_rgb_effects.c)
endif()

# Studio RPC / protobuf support intentionally excluded. RGB control is now
# keymap-only (see KEYMAP.md); the orphaned handler/proto files stay in-tree
# purely as a reference and are never compiled into the firmware.
