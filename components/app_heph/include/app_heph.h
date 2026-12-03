// SPDX-License-Identifier: Apache-2.0
#pragma once
/* Hephaestion-style screens, ported from the Grok sphere: full-screen canvases drawn in the sphere's look
 * (Claude and Grok usage so far). Each screen is a scene holding one 480 x 480 canvas image. */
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
} app_heph_ids_t;

/** True when this build has the screens (tools/make_heph_assets.py was run before building). */
bool app_heph_available(void);
esp_err_t app_heph_start(esp_gsp_handle_t ui, const app_heph_ids_t *ids);
void app_heph_scene_changed(uint16_t scene_id);
/** The relay's GET /summary body (voice minutes, Grok team usage, Claude plan usage). */
void app_heph_set_summary(const char *json);
/** A usage screen is showing: keep the summary fresh. */
bool app_heph_usage_visible(void);

#ifdef __cplusplus
}
#endif
