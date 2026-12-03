// SPDX-License-Identifier: Apache-2.0
#pragma once
/* Hephaestion-style screens, ported from the Grok sphere: full-screen canvases drawn in the sphere's look
 * (Claude and Grok usage; weather: next 24 hours, ten days, rain radar, sun and air;
 * cards from senders such as the Grok Bot, and the notification log; the Titanium and dive watch faces
 * and the cockpit timer). Each screen is a scene holding one 480 x 480 canvas image. */
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t claude_scene, claude_canvas;
    uint16_t grok_scene, grok_canvas;
    uint16_t wx24_scene, wx24_canvas, wxdays_scene, wxdays_canvas;
    uint16_t wxrain_scene, wxrain_canvas, wxsun_scene, wxsun_canvas;
    uint16_t card_scene, card_canvas, notes_scene, notes_canvas;
    uint16_t titanium_scene, titanium_canvas, dive_scene, dive_canvas, cockpit_scene, cockpit_canvas;
} app_heph_ids_t;

/** True when this build has the screens (tools/make_heph_assets.py was run before building). */
bool app_heph_available(void);
esp_err_t app_heph_start(esp_gsp_handle_t ui, const app_heph_ids_t *ids);
void app_heph_scene_changed(uint16_t scene_id);
/** The relay's GET /summary body (voice minutes, Grok team usage, Claude plan usage). */
void app_heph_set_summary(const char *json);
/** A usage screen is showing: keep the summary fresh. */
bool app_heph_usage_visible(void);
/** The relay's GET /weather body (now, d10, h24, sa). */
void app_heph_set_weather(const char *json);
/** A weather page is showing: keep the weather fresh. */
bool app_heph_weather_visible(void);
/** Touch while one of these screens shows (screen pixels); true = consumed. */
bool app_heph_input(int32_t x, int32_t y, bool pressed);

#ifdef __cplusplus
}
#endif
