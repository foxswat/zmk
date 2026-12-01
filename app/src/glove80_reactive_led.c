/* SPDX-License-Identifier: MIT */

#include <stdlib.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <dt-bindings/zmk/keys.h>

#include "glove80_reactive_led.h"
#include "glove80_reactive_led_layout.h"

#define T2_LED 1
#define LEFT_T2_POSITION 53
#define RIGHT_T2_POSITION 56
#define ESCAPE_POSITION 34
#define ENTER_POSITION 73
#define BACKSPACE_POSITION 69
#define CTRL_H_POSITION 40
#define RIPPLE_RADIUS 150
#define RIPPLE_TRAVEL_MS_PER_KEY 48
#define RIPPLE_FADE_MS 78
#define RIPPLE_DURATION_MS (RIPPLE_RADIUS * RIPPLE_TRAVEL_MS_PER_KEY / 100 + RIPPLE_FADE_MS)
#define ACCENT_DURATION_MS 125
#define ESCAPE_STEP_MS 30
#define ENTER_STEP_MS 28
#define DELETE_STEP_MS 36
#define DELETE_FADE_MS 80
#define DELETE_REPEAT_MS (DELETE_FADE_MS + 2 * DELETE_STEP_MS + 16)
#define MAX_PULSES 8

#define SHIFT_MODIFIERS (MOD_LSFT | MOD_RSFT)
#define CTRL_MODIFIERS (MOD_LCTL | MOD_RCTL)
#define ALT_MODIFIERS (MOD_LALT | MOD_RALT)
#define GUI_MODIFIERS (MOD_LGUI | MOD_RGUI)

BUILD_ASSERT(ARRAY_SIZE(glove80_reactive_led_layout) ==
             DT_PROP(DT_CHOSEN(zmk_underglow), chain_length));

// Esc contracts from the home row toward the left pinky. Enter travels from the
// right thumb across Space to the closest bridge into the main keywell.
static const uint8_t escape_path[] = {36, 35, ESCAPE_POSITION};
static const uint8_t enter_path[] = {ENTER_POSITION, 74, 75, 76};
static const uint8_t backspace_path[] = {71, 70, BACKSPACE_POSITION};
static const uint8_t ctrl_h_delete_path[] = {42, 41, CTRL_H_POSITION};

struct feedback_pulse {
    int64_t started_at;
    uint8_t led;
    enum glove80_feedback feedback;
};

struct reactive_key_state {
    struct feedback_pulse pulses[MAX_PULSES];
    uint8_t pulse_count;
    uint8_t next_pulse;
    bool enabled;
    bool physical_down[ARRAY_SIZE(glove80_reactive_led_layout)];
    uint8_t held[ARRAY_SIZE(glove80_reactive_led_layout)];
    int64_t held_delete_started_at;
};

struct reactive_pixel {
    struct led_rgb color;
    uint8_t strength;
};

static struct k_spinlock key_state_lock;
static struct reactive_key_state key_state = {.enabled = true};
static struct reactive_pixel frame[ARRAY_SIZE(glove80_reactive_led_layout)];

static const struct led_rgb palette[GLOVE80_FEEDBACK_COUNT] = {
    [GLOVE80_FEEDBACK_ESCAPE] = {.r = 220, .g = 126, .b = 52},
    [GLOVE80_FEEDBACK_ENTER] = {.r = 204, .g = 224, .b = 232},
    [GLOVE80_FEEDBACK_CANCEL] = {.r = 220, .g = 126, .b = 52},
    [GLOVE80_FEEDBACK_SHIFT_CHORD] = {.r = 39, .g = 177, .b = 170},
    [GLOVE80_FEEDBACK_CTRL_CHORD] = {.r = 74, .g = 111, .b = 181},
    [GLOVE80_FEEDBACK_ALT_CHORD] = {.r = 138, .g = 90, .b = 178},
    [GLOVE80_FEEDBACK_GUI_CHORD] = {.r = 155, .g = 167, .b = 182},
    [GLOVE80_FEEDBACK_VOICE_HELD] = {.r = 44, .g = 191, .b = 138},
    [GLOVE80_FEEDBACK_DELETE] = {.r = 188, .g = 66, .b = 112},
    [GLOVE80_FEEDBACK_TAB] = {.r = 114, .g = 83, .b = 146},
    [GLOVE80_FEEDBACK_SPACE] = {.r = 62, .g = 82, .b = 94},
    [GLOVE80_FEEDBACK_NAVIGATION] = {.r = 42, .g = 126, .b = 109},
};

static int led_at_position(uint32_t position) {
    for (size_t led = 0; led < ARRAY_SIZE(glove80_reactive_led_layout); led++) {
        if (position == glove80_reactive_led_layout[led].position) {
            return led;
        }
    }
    return -1;
}

static bool position_waits_for_keycode(uint32_t position) {
    // The Base layout's mod-taps, Lower key, and the two FreeFlow keys.
    return position == 22 || position == ESCAPE_POSITION ||
           (position >= 52 && position <= 57 && position != 54) ||
           (position >= 69 && position <= ENTER_POSITION + 1);
}

enum glove80_feedback zmk_glove80_feedback_classify(uint32_t position, uint32_t keycode,
                                                    uint8_t modifiers) {
    enum glove80_feedback unmodified = GLOVE80_FEEDBACK_NONE;
    switch (keycode) {
    case LSHFT:
    case RSHFT:
        return GLOVE80_FEEDBACK_SHIFT_HELD;
    case LCTRL:
    case RCTRL:
        return GLOVE80_FEEDBACK_CTRL_HELD;
    case LALT:
    case RALT:
        return GLOVE80_FEEDBACK_ALT_HELD;
    case LGUI:
    case RGUI:
        return GLOVE80_FEEDBACK_GUI_HELD;
    case GLOBE:
        return position == LEFT_T2_POSITION || position == RIGHT_T2_POSITION
                   ? GLOVE80_FEEDBACK_VOICE_HELD
                   : GLOVE80_FEEDBACK_NONE;
    case ESC:
        return GLOVE80_FEEDBACK_ESCAPE;
    case RET:
    case KP_ENTER:
        return GLOVE80_FEEDBACK_ENTER;
    case BACKSPACE:
    case DELETE:
        return GLOVE80_FEEDBACK_DELETE;
    case TAB:
        unmodified = GLOVE80_FEEDBACK_TAB;
        break;
    case SPACE:
        unmodified = GLOVE80_FEEDBACK_SPACE;
        break;
    case C:
        if (modifiers && !(modifiers & ~CTRL_MODIFIERS)) {
            return GLOVE80_FEEDBACK_CANCEL;
        }
        break;
    case LEFT:
    case RIGHT:
    case UP:
    case DOWN:
        if (modifiers & SHIFT_MODIFIERS) {
            return GLOVE80_FEEDBACK_SHIFT_CHORD;
        }
        unmodified = GLOVE80_FEEDBACK_NAVIGATION;
        break;
    case HOME:
    case END:
    case PG_UP:
    case PG_DN:
        unmodified = GLOVE80_FEEDBACK_NAVIGATION;
        break;
    }

    if (modifiers & CTRL_MODIFIERS) {
        return GLOVE80_FEEDBACK_CTRL_CHORD;
    }
    if (modifiers & SHIFT_MODIFIERS) {
        return GLOVE80_FEEDBACK_SHIFT_CHORD;
    }
    if (modifiers & ALT_MODIFIERS) {
        return GLOVE80_FEEDBACK_ALT_CHORD;
    }
    if (modifiers & GUI_MODIFIERS) {
        return GLOVE80_FEEDBACK_GUI_CHORD;
    }
    if (unmodified != GLOVE80_FEEDBACK_NONE) {
        return unmodified;
    }
    return position_waits_for_keycode(position) ? GLOVE80_FEEDBACK_TYPING : GLOVE80_FEEDBACK_NONE;
}

static void add_pulse(uint8_t led, enum glove80_feedback feedback, int64_t now) {
    key_state.pulses[key_state.next_pulse] =
        (struct feedback_pulse){.led = led, .feedback = feedback, .started_at = now};
    key_state.next_pulse = (key_state.next_pulse + 1) % MAX_PULSES;
    key_state.pulse_count = MIN(key_state.pulse_count + 1, MAX_PULSES);
}

static void resolve_pulse(uint8_t led, enum glove80_feedback feedback, int64_t now) {
    if (feedback != GLOVE80_FEEDBACK_TYPING) {
        for (int i = 0; i < key_state.pulse_count; i++) {
            const int index = (key_state.next_pulse + MAX_PULSES - 1 - i) % MAX_PULSES;
            struct feedback_pulse *pulse = &key_state.pulses[index];
            if (pulse->led == led && pulse->feedback == GLOVE80_FEEDBACK_TYPING &&
                now - pulse->started_at < RIPPLE_DURATION_MS) {
                pulse->feedback = feedback;
                pulse->started_at = now;
                return;
            }
        }
    }
    add_pulse(led, feedback, now);
}

bool zmk_glove80_reactive_led_is_enabled(void) {
    const k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    const bool enabled = key_state.enabled;
    k_spin_unlock(&key_state_lock, lock);
    return enabled;
}

void zmk_glove80_reactive_led_set_enabled(bool enabled) {
    const k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    key_state.enabled = enabled;
    if (!enabled) {
        key_state.pulse_count = 0;
        key_state.next_pulse = 0;
    }
    k_spin_unlock(&key_state_lock, lock);
}

bool zmk_glove80_reactive_led_key_changed(uint32_t position, bool pressed) {
    const int led = led_at_position(position);
    if (led < 0) {
        return false;
    }

    const int64_t now = k_uptime_get();
    const k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    key_state.physical_down[led] = pressed;
    bool update = false;
    if (!pressed) {
        // This also clears a right-side held light if a split message was lost.
        update = key_state.enabled && key_state.held[led] != GLOVE80_FEEDBACK_NONE;
        key_state.held[led] = GLOVE80_FEEDBACK_NONE;
    } else if (key_state.enabled && !position_waits_for_keycode(position)) {
        add_pulse(led, GLOVE80_FEEDBACK_TYPING, now);
        update = true;
    }
    k_spin_unlock(&key_state_lock, lock);
    return update;
}

bool zmk_glove80_reactive_led_feedback(uint32_t position, enum glove80_feedback feedback) {
    const int led = led_at_position(position);
    if (led < 0 || feedback <= GLOVE80_FEEDBACK_NONE || feedback >= GLOVE80_FEEDBACK_COUNT) {
        return false;
    }

    const int64_t now = k_uptime_get();
    const k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    bool update = false;
    if (feedback >= GLOVE80_FEEDBACK_SHIFT_HELD && feedback <= GLOVE80_FEEDBACK_VOICE_HELD) {
        // A delayed split feedback message must not relight an already released key.
        if (key_state.physical_down[led]) {
            key_state.held[led] = feedback;
            update = key_state.enabled;
        }
    } else if (key_state.enabled) {
        if (feedback == GLOVE80_FEEDBACK_DELETE && position == CTRL_H_POSITION &&
            key_state.physical_down[led]) {
            key_state.held[led] = GLOVE80_FEEDBACK_DELETE;
            key_state.held_delete_started_at = now;
        }
        resolve_pulse(led, feedback, now);
        update = true;
    }
    k_spin_unlock(&key_state_lock, lock);
    return update;
}

static void paint(int led, struct led_rgb color, int strength) {
    if (led >= 0 && strength > frame[led].strength) {
        frame[led] = (struct reactive_pixel){.color = color, .strength = strength};
    }
}

static void render_typing(const struct feedback_pulse *pulse, int elapsed_ms) {
    const int x = glove80_reactive_led_layout[pulse->led].x;
    const int y = glove80_reactive_led_layout[pulse->led].y;

    for (size_t led = 0; led < ARRAY_SIZE(frame); led++) {
        if (led == T2_LED) {
            continue;
        }

        const int dx = abs(glove80_reactive_led_layout[led].x - x);
        const int dy = abs(glove80_reactive_led_layout[led].y - y);
        const int distance = MAX(dx, dy) + 3 * MIN(dx, dy) / 8;
        const int age_ms = elapsed_ms - distance * RIPPLE_TRAVEL_MS_PER_KEY / 100;
        if (distance > RIPPLE_RADIUS || age_ms < 0 || age_ms >= RIPPLE_FADE_MS) {
            continue;
        }

        const int peak = 135 - distance * 60 / RIPPLE_RADIUS;
        // Tint the wave from teal at the key to muted violet at the edge.
        const struct led_rgb color = {.r = 24 + distance * 67 / RIPPLE_RADIUS,
                                      .g = 150 - distance * 92 / RIPPLE_RADIUS,
                                      .b = 135 + distance * 10 / RIPPLE_RADIUS};
        paint(led, color, peak * (RIPPLE_FADE_MS - age_ms) / RIPPLE_FADE_MS);
    }
}

static void render_path(const uint8_t *path, size_t count, int elapsed_ms, int interval_ms,
                        bool outward, struct led_rgb color) {
    for (size_t i = 0; i < count; i++) {
        const int age_ms = elapsed_ms - (int)i * interval_ms;
        if (age_ms < 0 || age_ms >= ACCENT_DURATION_MS) {
            continue;
        }

        const int distance = outward ? (int)i : (int)(count - i - 1);
        const int peak = 235 - distance * 43;
        paint(led_at_position(path[i]), color,
              peak * (ACCENT_DURATION_MS - age_ms) / ACCENT_DURATION_MS);
    }
}

static bool render_delete(uint8_t position, int64_t elapsed_ms, struct led_rgb color) {
    const uint8_t *path = &position;
    size_t count = 1;
    if (position == BACKSPACE_POSITION) {
        path = backspace_path;
        count = ARRAY_SIZE(backspace_path);
    } else if (position == CTRL_H_POSITION) {
        path = ctrl_h_delete_path;
        count = ARRAY_SIZE(ctrl_h_delete_path);
    }

    if (elapsed_ms >= DELETE_FADE_MS + (int)(count - 1) * DELETE_STEP_MS) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        const int age_ms = (int)elapsed_ms - (int)i * DELETE_STEP_MS;
        if (age_ms < 0 || age_ms >= DELETE_FADE_MS) {
            continue;
        }

        const int remaining = DELETE_FADE_MS - age_ms;
        const int peak = 220 - 20 * (int)(count - 1 - i);
        paint(led_at_position(path[i]), color,
              peak * remaining * remaining / (DELETE_FADE_MS * DELETE_FADE_MS));
    }
    return true;
}

static bool render_pulse(const struct feedback_pulse *pulse, int64_t elapsed_ms) {
    if (elapsed_ms < 0) {
        return true;
    }

    const uint8_t position = glove80_reactive_led_layout[pulse->led].position;
    const struct led_rgb color = palette[pulse->feedback];
    if (pulse->feedback == GLOVE80_FEEDBACK_TYPING) {
        if (elapsed_ms >= RIPPLE_DURATION_MS) {
            return false;
        }
        render_typing(pulse, elapsed_ms);
    } else if (pulse->feedback == GLOVE80_FEEDBACK_ESCAPE && position == ESCAPE_POSITION) {
        if (elapsed_ms >= ACCENT_DURATION_MS + (int)(ARRAY_SIZE(escape_path) - 1) * ESCAPE_STEP_MS) {
            return false;
        }
        render_path(escape_path, ARRAY_SIZE(escape_path), elapsed_ms, ESCAPE_STEP_MS, false, color);
    } else if (pulse->feedback == GLOVE80_FEEDBACK_ENTER && position == ENTER_POSITION) {
        if (elapsed_ms >= ACCENT_DURATION_MS + (int)(ARRAY_SIZE(enter_path) - 1) * ENTER_STEP_MS) {
            return false;
        }
        render_path(enter_path, ARRAY_SIZE(enter_path), elapsed_ms, ENTER_STEP_MS, true, color);
    } else if (pulse->feedback == GLOVE80_FEEDBACK_DELETE) {
        return render_delete(position, elapsed_ms, color);
    } else {
        if (elapsed_ms >= ACCENT_DURATION_MS) {
            return false;
        }
        paint(pulse->led, color, 225 * (ACCENT_DURATION_MS - (int)elapsed_ms) / ACCENT_DURATION_MS);
    }
    return true;
}

bool zmk_glove80_reactive_led_render(int64_t now, bool *animating) {
    const k_spinlock_key_t lock = k_spin_lock(&key_state_lock);
    const struct reactive_key_state snapshot = key_state;
    k_spin_unlock(&key_state_lock, lock);

    memset(frame, 0, sizeof(frame));
    *animating = false;
    if (!snapshot.enabled) {
        return false;
    }

    for (uint8_t i = 0; i < snapshot.pulse_count; i++) {
        *animating |= render_pulse(&snapshot.pulses[i], now - snapshot.pulses[i].started_at);
    }

    bool active = *animating;
    for (size_t led = 0; led < ARRAY_SIZE(frame); led++) {
        const enum glove80_feedback held = snapshot.held[led];
        if (held == GLOVE80_FEEDBACK_NONE) {
            continue;
        }

        if (held == GLOVE80_FEEDBACK_DELETE) {
            const int64_t held_ms = now - snapshot.held_delete_started_at;
            // The initial sweep is rendered by the press pulse above.
            if (held_ms >= DELETE_REPEAT_MS) {
                render_delete(CTRL_H_POSITION, held_ms % DELETE_REPEAT_MS, palette[held]);
            }
            *animating = true;
            active = true;
            continue;
        }

        // Held indicators own their LEDs so typing does not make them flicker.
        const bool voice = held == GLOVE80_FEEDBACK_VOICE_HELD;
        const enum glove80_feedback color =
            voice ? held : held - GLOVE80_FEEDBACK_SHIFT_HELD + GLOVE80_FEEDBACK_SHIFT_CHORD;
        frame[led] = (struct reactive_pixel){.color = palette[color], .strength = voice ? 220 : 115};
        active = true;
    }
    return active;
}

static uint8_t blend_channel(uint8_t base, uint8_t target, uint8_t strength, uint8_t max_channel) {
    return (base * (255 - strength) + target * max_channel / 255 * strength) / 255;
}

void zmk_glove80_reactive_led_blend(struct led_rgb *pixels, uint8_t max_channel) {
    for (size_t led = 0; led < ARRAY_SIZE(frame); led++) {
        const struct reactive_pixel pixel = frame[led];
        if (pixel.strength == 0) {
            continue;
        }

        pixels[led].r = blend_channel(pixels[led].r, pixel.color.r, pixel.strength, max_channel);
        pixels[led].g = blend_channel(pixels[led].g, pixel.color.g, pixel.strength, max_channel);
        pixels[led].b = blend_channel(pixels[led].b, pixel.color.b, pixel.strength, max_channel);
    }
}
