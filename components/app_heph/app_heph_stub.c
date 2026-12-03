// SPDX-License-Identifier: Apache-2.0
// Built instead of the screens when heph_assets.h is missing (it is not versioned; see tools/make_heph_assets.py).
#include "app_heph.h"

bool app_heph_available(void) { return false; }
esp_err_t app_heph_start(esp_gsp_handle_t ui, const app_heph_ids_t *ids) { (void)ui; (void)ids; return ESP_ERR_NOT_SUPPORTED; }
void app_heph_scene_changed(uint16_t scene_id) { (void)scene_id; }
void app_heph_set_summary(const char *json) { (void)json; }
bool app_heph_usage_visible(void) { return false; }
void app_heph_set_weather(const char *json) { (void)json; }
bool app_heph_weather_visible(void) { return false; }
bool app_heph_input(int32_t x, int32_t y, bool pressed) { (void)x; (void)y; (void)pressed; return false; }
