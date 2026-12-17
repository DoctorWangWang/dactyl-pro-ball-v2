// Copyright 2026 Roman Kuzmitskii (@damex)
// SPDX-License-Identifier: MIT

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <zmk/split/transport/types.h>

typedef void (*esb_split_rx_event_handler_t)(
    uint8_t source, const struct zmk_split_transport_peripheral_event *event);

/* Decodes events in packet order and calls the handler synchronously. */
void esb_split_rx_handle(uint8_t source, const uint8_t *data, size_t length,
                         esb_split_rx_event_handler_t event_handler);
