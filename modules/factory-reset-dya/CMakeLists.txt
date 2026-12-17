# Copyright (c) 2026
# SPDX-License-Identifier: MIT

if(CONFIG_ZMK_FACTORY_RESET_KEY)
    target_sources(app PRIVATE src/behavior_factory_reset.c)
endif()
