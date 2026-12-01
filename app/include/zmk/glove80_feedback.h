/* SPDX-License-Identifier: MIT */

#pragma once

#include <stdint.h>

enum glove80_feedback {
    GLOVE80_FEEDBACK_NONE,
    GLOVE80_FEEDBACK_TYPING,
    GLOVE80_FEEDBACK_ESCAPE,
    GLOVE80_FEEDBACK_ENTER,
    GLOVE80_FEEDBACK_CANCEL,
    GLOVE80_FEEDBACK_SHIFT_CHORD,
    GLOVE80_FEEDBACK_CTRL_CHORD,
    GLOVE80_FEEDBACK_ALT_CHORD,
    GLOVE80_FEEDBACK_GUI_CHORD,
    GLOVE80_FEEDBACK_SHIFT_HELD,
    GLOVE80_FEEDBACK_CTRL_HELD,
    GLOVE80_FEEDBACK_ALT_HELD,
    GLOVE80_FEEDBACK_GUI_HELD,
    GLOVE80_FEEDBACK_VOICE_HELD,
    GLOVE80_FEEDBACK_DELETE,
    GLOVE80_FEEDBACK_TAB,
    GLOVE80_FEEDBACK_SPACE,
    GLOVE80_FEEDBACK_NAVIGATION,
    GLOVE80_FEEDBACK_COUNT,
};

enum glove80_feedback zmk_glove80_feedback_classify(uint32_t position, uint32_t keycode,
                                                    uint8_t modifiers);
void zmk_rgb_underglow_glove80_feedback(uint32_t position, enum glove80_feedback feedback);
