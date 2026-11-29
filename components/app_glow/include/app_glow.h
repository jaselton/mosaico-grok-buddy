// SPDX-License-Identifier: Apache-2.0
#pragma once
/*
 * The Interaction module's six RGB LEDs as a mood light that follows the face:
 * blue breathing while listening, an amber chase while thinking, a cyan pulse
 * with Grok's voice, red while an alarm rings, a fill gauge for a running
 * timer and a warm sunrise in the ten minutes before an alarm. Off otherwise.
 */
#include <stdbool.h>
#include <stdint.h>

#include "app_buddy.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Drive the LEDs of the Interaction module in `slot` (bsp_subboard_slot_t). */
esp_err_t app_glow_start(int slot, app_buddy_handle_t buddy);

/** Brief colour flash (e.g. a welcome), fading out over ms. Any task. */
void app_glow_flash(uint8_t r, uint8_t g, uint8_t b, int ms);

/** Room light 0..100 (-1 unknown) and night dimming, for brightness. Any task. */
void app_glow_set_ambient(int light, bool night);

/** Turn the light off entirely (the face is asleep). Any task. */
void app_glow_set_off(bool off);

#ifdef __cplusplus
}
#endif
