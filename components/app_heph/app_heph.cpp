// SPDX-License-Identifier: Apache-2.0
// Scene plumbing for the Hephaestion-style screens: one shared 480 x 480 buffer, drawn when the showing screen's
// key changes (new data, a minute passing) and copied out by the canvas draw callback.
#include "app_heph.h"

#include <atomic>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "heph_faces.h"

static const char* TAG = "app_heph";

namespace {
struct Screen { uint16_t scene, canvas; void (*draw)(); uint32_t (*key)(); };
Screen screens[2];
int nScreens = 0, shown = -1;
uint32_t lastKey = 0xFFFFFFFFu;
esp_gsp_handle_t ui = nullptr;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
char* pending = nullptr;          // summary JSON from the relay task, parsed on the UI tick
bool pendingNew = false;

void draw_cb(const esp_gsp_canvas_surface_t* s, void* ctx) {
  (void)ctx;
  if (s->pixel_format != ESP_GSP_CANVAS_PIXEL_RGB565 || !heph::fb) return;
  uint16_t* px = (uint16_t*)s->pixels;
  const int stride = (int)(s->stride_bytes / 2);
  for (int y = 0; y < s->height; ++y) memcpy(px + y * stride, heph::fb + (s->y + y) * heph::PW + s->x, (size_t)s->width * 2);
}

void redraw(bool force) {
  if (shown < 0) return;
  const Screen& sc = screens[shown];
  const uint32_t k = sc.key();
  if (!force && k == lastKey) return;
  lastKey = k;
  sc.draw();
  esp_gsp_canvas_invalidate(ui, sc.canvas);
}

void tick(esp_gsp_handle_t, void*) {
  static char local[1280];
  bool fresh = false;
  portENTER_CRITICAL(&lock);
  if (pendingNew && pending) { strlcpy(local, pending, sizeof local); pendingNew = false; fresh = true; }
  portEXIT_CRITICAL(&lock);
  if (fresh) heph::set_summary(local);
  redraw(false);
}
}  // namespace

extern "C" bool app_heph_available(void) { return true; }

extern "C" esp_err_t app_heph_start(esp_gsp_handle_t h, const app_heph_ids_t* ids) {
  ui = h;
  heph::fb = (uint16_t*)heap_caps_malloc(heph::PW * heph::PW * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  pending = (char*)heap_caps_calloc(1, 1280, MALLOC_CAP_SPIRAM);
  if (!heph::fb || !pending) return ESP_ERR_NO_MEM;
  heph::fill(0);
  screens[nScreens++] = {ids->claude_scene, ids->claude_canvas, heph::draw_claude, heph::usage_key};
  screens[nScreens++] = {ids->grok_scene, ids->grok_canvas, heph::draw_grok, heph::usage_key};
  esp_gsp_timer_create(ui, 250, tick, nullptr);
  ESP_LOGI(TAG, "%d screens ready", nScreens);
  return ESP_OK;
}

extern "C" void app_heph_scene_changed(uint16_t scene_id) {
  shown = -1;
  for (int i = 0; i < nScreens; i++) if (screens[i].scene == scene_id) shown = i;
  if (shown < 0) return;
  esp_gsp_canvas_set_draw_cb(ui, screens[shown].canvas, draw_cb, nullptr);
  redraw(true);
}

extern "C" void app_heph_set_summary(const char* json) {
  if (!json || !pending) return;
  portENTER_CRITICAL(&lock);
  strlcpy(pending, json, 1280); pendingNew = true;
  portEXIT_CRITICAL(&lock);
}

extern "C" bool app_heph_usage_visible(void) { return shown >= 0; }
