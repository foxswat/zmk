/*
 * Copyright (c) 2020 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include <drivers/behavior.h>
#include <zephyr/logging/log.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <zmk/event_manager.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/modifiers_state_changed.h>
#include <zmk/hid.h>
#include <dt-bindings/zmk/hid_usage_pages.h>
#include <zmk/endpoints.h>

#if IS_ENABLED(CONFIG_ZMK_GLOVE80_REACTIVE_LED)
#include <zmk/events/position_state_changed.h>
#include <zmk/glove80_feedback.h>

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zephyr/device.h>
#include <dt-bindings/zmk/rgb.h>
#include <zmk/behavior.h>
#include <zmk/split/central.h>
#include <zmk/workqueue.h>

struct split_feedback {
    uint32_t position;
    enum glove80_feedback feedback;
    uint8_t source;
};

K_MSGQ_DEFINE(split_feedback_queue, sizeof(struct split_feedback), 12, 4);

static void send_split_feedback(struct k_work *work) {
    struct split_feedback feedback;
    while (k_msgq_get(&split_feedback_queue, &feedback, K_NO_WAIT) == 0) {
        struct zmk_behavior_binding binding = {
            .behavior_dev = DEVICE_DT_NAME(DT_NODELABEL(rgb_ug)),
            .param1 = RGB_GLOVE80_FEEDBACK_CMD,
            .param2 = feedback.feedback,
        };
        const struct zmk_behavior_binding_event event = {
            .position = feedback.position,
            .source = feedback.source,
            .timestamp = k_uptime_get(),
        };
        zmk_split_central_invoke_behavior(feedback.source, &binding, event, true);
    }
}

static K_WORK_DEFINE(split_feedback_work, send_split_feedback);
#endif

static void show_glove80_feedback(const struct zmk_keycode_state_changed *ev) {
    if (!ev->has_position) {
        return;
    }

    // Show held modifiers that reach the report. Encoded punctuation remains a typing pulse.
    const uint8_t modifiers = zmk_hid_get_explicit_mods() &
                              zmk_hid_get_keyboard_report()->body.modifiers;
    const enum glove80_feedback feedback = zmk_glove80_feedback_classify(
        ev->position, ZMK_HID_USAGE(ev->usage_page, ev->keycode), modifiers);
    if (feedback == GLOVE80_FEEDBACK_NONE) {
        return;
    }

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (ev->source != ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL) {
        const struct split_feedback request = {
            .position = ev->position, .feedback = feedback, .source = ev->source};
        // Lighting must never delay key reports, even when the split link is busy.
        if (k_msgq_put(&split_feedback_queue, &request, K_NO_WAIT) == 0) {
            k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &split_feedback_work);
        }
        return;
    }
#endif
    zmk_rgb_underglow_glove80_feedback(ev->position, feedback);
}
#endif

static int hid_listener_keycode_pressed(const struct zmk_keycode_state_changed *ev) {
    int err, explicit_mods_changed, implicit_mods_changed;

    if (!is_mod(ev->usage_page, ev->keycode) &&
        zmk_hid_is_pressed(ZMK_HID_USAGE(ev->usage_page, ev->keycode))) {
        LOG_DBG("unregistering usage_page 0x%02X keycode 0x%02X since it was already pressed",
                ev->usage_page, ev->keycode);
        err = zmk_hid_release(ZMK_HID_USAGE(ev->usage_page, ev->keycode));
        if (err < 0) {
            LOG_DBG("Unable to pre-release keycode (%d)", err);
            return err;
        }
        err = zmk_endpoints_send_report(ev->usage_page);
        if (err < 0) {
            LOG_ERR("Failed to send key report for pre-releasing keycode (%d)", err);
        }
    }

    LOG_DBG("usage_page 0x%02X keycode 0x%02X implicit_mods 0x%02X explicit_mods 0x%02X",
            ev->usage_page, ev->keycode, ev->implicit_modifiers, ev->explicit_modifiers);
    err = zmk_hid_press(ZMK_HID_USAGE(ev->usage_page, ev->keycode));
    if (err < 0) {
        LOG_DBG("Unable to press keycode");
        return err;
    }
    explicit_mods_changed = zmk_hid_register_mods(ev->explicit_modifiers);
    implicit_mods_changed = zmk_hid_implicit_modifiers_press(ev->implicit_modifiers);
    if (ev->usage_page != HID_USAGE_KEY &&
        (explicit_mods_changed > 0 || implicit_mods_changed > 0)) {
        err = zmk_endpoints_send_report(HID_USAGE_KEY);
        if (err < 0) {
            LOG_ERR("Failed to send key report for changed mofifiers for consumer page event (%d)",
                    err);
        }
    }

    err = zmk_endpoints_send_report(ev->usage_page);
#if IS_ENABLED(CONFIG_ZMK_GLOVE80_REACTIVE_LED)
    show_glove80_feedback(ev);
#endif
    return err;
}

static int hid_listener_keycode_released(const struct zmk_keycode_state_changed *ev) {
    int err, explicit_mods_changed, implicit_mods_changed;

    LOG_DBG("usage_page 0x%02X keycode 0x%02X implicit_mods 0x%02X explicit_mods 0x%02X",
            ev->usage_page, ev->keycode, ev->implicit_modifiers, ev->explicit_modifiers);
    err = zmk_hid_release(ZMK_HID_USAGE(ev->usage_page, ev->keycode));
    if (err < 0) {
        LOG_DBG("Unable to release keycode");
        return err;
    }

#if IS_ENABLED(CONFIG_ZMK_HID_SEPARATE_MOD_RELEASE_REPORT)

    // send report of normal key release early to fix the issue
    // of some programs recognizing the implicit_mod release before the actual key release
    err = zmk_endpoints_send_report(ev->usage_page);
    if (err < 0) {
        LOG_ERR("Failed to send key report for the released keycode (%d)", err);
    }

#endif // IS_ENABLED(CONFIG_ZMK_HID_SEPARATE_MOD_RELEASE_REPORT)

    explicit_mods_changed = zmk_hid_unregister_mods(ev->explicit_modifiers);
    // There is a minor issue with this code.
    // If LC(A) is pressed, then LS(B), then LC(A) is released, the shift for B will be released
    // prematurely. This causes if LS(B) to repeat like Bbbbbbbb when pressed for a long time.
    // Solving this would require keeping track of which key's implicit modifiers are currently
    // active and only releasing modifiers at that time.
    implicit_mods_changed = zmk_hid_implicit_modifiers_release();

    if (ev->usage_page != HID_USAGE_KEY &&
        (explicit_mods_changed > 0 || implicit_mods_changed > 0)) {
        err = zmk_endpoints_send_report(HID_USAGE_KEY);
        if (err < 0) {
            LOG_ERR("Failed to send key report for changed mofifiers for consumer page event (%d)",
                    err);
        }
    }
    return zmk_endpoints_send_report(ev->usage_page);
}

int hid_listener(const zmk_event_t *eh) {
    const struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);
    if (ev) {
        if (ev->state) {
            hid_listener_keycode_pressed(ev);
        } else {
            hid_listener_keycode_released(ev);
        }
    }
    return 0;
}

ZMK_LISTENER(hid_listener, hid_listener);
ZMK_SUBSCRIPTION(hid_listener, zmk_keycode_state_changed);
