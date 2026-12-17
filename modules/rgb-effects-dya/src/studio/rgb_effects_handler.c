/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: MIT
 *
 * Custom Studio RPC handler for the "rgb_effects" subsystem.
 */

#include <pb_decode.h>
#include <pb_encode.h>
#include <zephyr/kernel.h>

#include <zmk/studio/custom.h>
#include <cormoran/zmk/custom_settings.h>
#include <zmk/rgb_effects.h>

#include <rgb_effects.pb.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

static struct zmk_rpc_custom_subsystem_meta rgb_effects_meta = {
    // Leave UI URLs empty: the forked DYA Studio renders this subsystem
    // natively. A standalone page can be pointed at later.
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS(),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

static bool rgb_effects_rpc_handle_request(const zmk_custom_CallRequest *raw_request,
                                           pb_callback_t *encode_response);

ZMK_RPC_CUSTOM_SUBSYSTEM(rgb_effects, &rgb_effects_meta, rgb_effects_rpc_handle_request);

ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(rgb_effects, rgb_effects_Response);

static void state_to_pb(rgb_effects_State *pb) {
    struct zmk_rgb_effects_state s;
    if (zmk_rgb_effects_get_state(&s) != 0) {
        memset(&s, 0, sizeof(s));
    }
    pb->on = s.on;
    pb->effect = s.effect;
    pb->brightness = s.brightness;
    pb->speed = s.speed;
    pb->hue = s.hue;
    pb->sat = s.sat;
    pb->effect_count = ZMK_RGB_EFFECTS_EFFECT_COUNT;
}

static void pb_to_state(const rgb_effects_State *pb) {
    struct zmk_rgb_effects_state s = {
        .on = pb->on,
        .effect = (uint8_t)pb->effect,
        .brightness = (uint8_t)pb->brightness,
        .speed = (uint8_t)pb->speed,
        .hue = (uint16_t)pb->hue,
        .sat = (uint8_t)pb->sat,
    };
    zmk_rgb_effects_set_state(&s);
}

static bool rgb_effects_rpc_handle_request(const zmk_custom_CallRequest *raw_request,
                                           pb_callback_t *encode_response) {
    rgb_effects_Response *resp =
        ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(rgb_effects, encode_response);

    rgb_effects_Request req = rgb_effects_Request_init_zero;

    pb_istream_t stream =
        pb_istream_from_buffer(raw_request->payload.bytes, raw_request->payload.size);
    if (!pb_decode(&stream, rgb_effects_Request_fields, &req)) {
        LOG_WRN("Failed to decode rgb_effects request: %s", PB_GET_ERROR(&stream));
        return true;
    }

    switch (req.which_request_type) {
    case rgb_effects_Request_get_state_tag:
        resp->which_response_type = rgb_effects_Response_get_state_tag;
        /* state is a nanopb optional submessage: without has_state = true the
         * encoder skips it entirely and the client decodes state as undefined. */
        resp->response_type.get_state.has_state = true;
        state_to_pb(&resp->response_type.get_state.state);
        break;
    case rgb_effects_Request_set_state_tag:
        if (req.request_type.set_state.has_state) {
            /* Writing each custom setting raises a setting-changed event,
             * which the custom-settings Studio layer turns into a
             * notification on the SAME single BLE/USB transport that is
             * still carrying this RPC response. Six writes = six
             * notifications racing the response; on BLE that starves the
             * response until the client's 30s timeout and desyncs the
             * shared RPC stream for subsequent calls (e.g. keymap edits).
             * This RPC response already reports the new state, so bracket
             * the writes exactly like the custom-settings RPC handler does
             * and suppress the redundant notifications. */
            zmk_custom_settings_notify_suppress_begin();
            pb_to_state(&req.request_type.set_state.state);
            zmk_custom_settings_notify_suppress_end();
        }
        resp->which_response_type = rgb_effects_Response_set_state_tag;
        resp->response_type.set_state.has_state = true;
        state_to_pb(&resp->response_type.set_state.state);
        break;
    default:
        LOG_WRN("Unsupported rgb_effects request type: %d", req.which_request_type);
        return false;
    }

    return true;
}
