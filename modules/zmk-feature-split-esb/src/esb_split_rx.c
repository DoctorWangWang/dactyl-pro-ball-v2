// Copyright 2026 Roman Kuzmitskii (@damex)
// SPDX-License-Identifier: MIT

#include <zephyr/logging/log.h>

#include "esb_split_rx.h"
#include "esb_wire.h"

LOG_MODULE_DECLARE(zmk_split_esb, CONFIG_ZMK_SPLIT_ESB_LOG_LEVEL);

void esb_split_rx_handle(uint8_t source, const uint8_t *data, size_t length,
                         esb_split_rx_event_handler_t event_handler) {
    size_t offset = 0;
    while (offset < length) {
        struct zmk_split_transport_peripheral_event event;
        size_t consumed = esb_wire_decode_event(&data[offset], length - offset, &event);
        if (consumed == 0) {
            LOG_WRN("Dropping packet, undecodable event at offset %u", (unsigned int)offset);
            LOG_HEXDUMP_DBG(data, length, "undecodable payload");
            return;
        }
        offset += consumed;
        event_handler(source, &event);
    }
}
