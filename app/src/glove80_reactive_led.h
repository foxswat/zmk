/* SPDX-License-Identifier: MIT */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/led_strip.h>
#include <zmk/glove80_feedback.h>

bool zmk_glove80_reactive_led_is_enabled(void);
void zmk_glove80_reactive_led_set_enabled(bool enabled);
bool zmk_glove80_reactive_led_key_changed(uint32_t position, bool pressed);
bool zmk_glove80_reactive_led_feedback(uint32_t position, enum glove80_feedback feedback);
bool zmk_glove80_reactive_led_render(int64_t now, bool *animating);
void zmk_glove80_reactive_led_blend(struct led_rgb *pixels, uint8_t max_channel);
