/* SPDX-License-Identifier: MIT */

#include <stdlib.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>

#include "glove80_reactive_led.h"
#include "glove80_reactive_led_layout.h"

#define T2_LED 1
#define RIPPLE_RADIUS 380
#define RIPPLE_TRAVEL_MS_PER_KEY 55
#define RIPPLE_FADE_MS 105
#define RIPPLE_DURATION_MS (RIPPLE_RADIUS * RIPPLE_TRAVEL_MS_PER_KEY / 100 + RIPPLE_FADE_MS)
#define BREATH_PERIOD_MS 1100
#define MAX_RIPPLES 6

BUILD_ASSERT(ARRAY_SIZE(glove80_reactive_led_layout) ==
             DT_PROP(DT_CHOSEN(zmk_underglow), chain_length));

struct typing_ripple {
    int64_t started_at;
    uint8_t led;
};

struct reactive_key_state {
    struct typing_ripple ripples[MAX_RIPPLES];
    uint8_t ripple_count;
    uint8_t next_ripple;
    bool enabled;
    bool voice_held;
    int64_t voice_started_at;
};

struct reactive_pixel {
    uint8_t strength;
    uint8_t distance_mix;
};

static struct k_spinlock key_state_lock;
static struct reactive_key_state key_state = {.enabled = true};
static struct reactive_pixel frame[ARRAY_SIZE(glove80_reactive_led_layout)];

bool zmk_glove80_reactive_led_is_enabled(void) {
    k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    const bool enabled = key_state.enabled;
    k_spin_unlock(&key_state_lock, lock);
    return enabled;
}

void zmk_glove80_reactive_led_set_enabled(bool enabled) {
    k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    key_state.enabled = enabled;
    if (!enabled) {
        key_state.ripple_count = 0;
        key_state.next_ripple = 0;
    }
    k_spin_unlock(&key_state_lock, lock);
}

bool zmk_glove80_reactive_led_key_changed(uint32_t position, bool pressed) {
    if (!pressed && position != glove80_reactive_led_layout[T2_LED].position) {
        return false;
    }

    for (uint8_t led = 0; led < ARRAY_SIZE(glove80_reactive_led_layout); led++) {
        if (position != glove80_reactive_led_layout[led].position) {
            continue;
        }

        const int64_t now = k_uptime_get();
        k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
        if (led == T2_LED) {
            key_state.voice_held = pressed;
            key_state.voice_started_at = now;
        } else if (key_state.enabled) {
            key_state.ripples[key_state.next_ripple] =
                (struct typing_ripple){.led = led, .started_at = now};
            key_state.next_ripple = (key_state.next_ripple + 1) % MAX_RIPPLES;
            key_state.ripple_count = MIN(key_state.ripple_count + 1, MAX_RIPPLES);
        }
        const bool enabled = key_state.enabled;
        k_spin_unlock(&key_state_lock, lock);
        return enabled;
    }
    return false;
}

static void render_ripple(const struct typing_ripple *ripple, int elapsed_ms) {
    const int origin_x = glove80_reactive_led_layout[ripple->led].x;
    const int origin_y = glove80_reactive_led_layout[ripple->led].y;

    for (uint8_t led = 0; led < ARRAY_SIZE(frame); led++) {
        if (led == T2_LED) {
            continue;
        }

        const int dx = abs(glove80_reactive_led_layout[led].x - origin_x);
        const int dy = abs(glove80_reactive_led_layout[led].y - origin_y);
        // Approximate the radial distance without floating-point work in each frame.
        const int distance = MAX(dx, dy) + 3 * MIN(dx, dy) / 8;
        const int age_ms = elapsed_ms - distance * RIPPLE_TRAVEL_MS_PER_KEY / 100;
        if (distance > RIPPLE_RADIUS || age_ms < 0 || age_ms >= RIPPLE_FADE_MS) {
            continue;
        }

        const int peak = 235 - distance * 105 / RIPPLE_RADIUS;
        const int strength = peak * (RIPPLE_FADE_MS - age_ms) / RIPPLE_FADE_MS;
        if (strength > frame[led].strength) {
            frame[led].strength = strength;
            frame[led].distance_mix = distance * 255 / RIPPLE_RADIUS;
        }
    }
}

bool zmk_glove80_reactive_led_render(int64_t now) {
    const k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    const struct reactive_key_state snapshot = key_state;
    k_spin_unlock(&key_state_lock, lock);

    memset(frame, 0, sizeof(frame));
    if (!snapshot.enabled) {
        return false;
    }
    bool active = snapshot.voice_held;
    for (uint8_t i = 0; i < snapshot.ripple_count; i++) {
        const int64_t elapsed_ms = now - snapshot.ripples[i].started_at;
        if (elapsed_ms >= 0 && elapsed_ms < RIPPLE_DURATION_MS) {
            render_ripple(&snapshot.ripples[i], elapsed_ms);
            active = true;
        }
    }

    if (snapshot.voice_held) {
        const int phase = MAX(0, now - snapshot.voice_started_at) % BREATH_PERIOD_MS;
        const int half_period = BREATH_PERIOD_MS / 2;
        const int crest = abs(phase - half_period);
        // Start at full intensity and keep a visible floor until key-up.
        frame[T2_LED].strength = 95 + 160 * crest * crest / (half_period * half_period);
    }
    return active;
}

static uint8_t blend_channel(uint8_t base, uint8_t target, uint8_t strength) {
    return (base * (255 - strength) + target * strength) / 255;
}

void zmk_glove80_reactive_led_blend(struct led_rgb *pixels, uint8_t max_channel) {
    for (uint8_t led = 0; led < ARRAY_SIZE(frame); led++) {
        const struct reactive_pixel pixel = frame[led];
        if (pixel.strength == 0) {
            continue;
        }

        // Cyan at the point of impact, violet at the outer edge, mint for voice.
        const int red = led == T2_LED ? 8 : 12 + pixel.distance_mix * 108 / 255;
        const int green = led == T2_LED ? 210 : 135 - pixel.distance_mix * 92 / 255;
        const int blue = led == T2_LED ? 113 : 192 + pixel.distance_mix * 32 / 255;
        pixels[led].r = blend_channel(pixels[led].r, red * max_channel / 255, pixel.strength);
        pixels[led].g = blend_channel(pixels[led].g, green * max_channel / 255, pixel.strength);
        pixels[led].b = blend_channel(pixels[led].b, blue * max_channel / 255, pixel.strength);
    }
}
