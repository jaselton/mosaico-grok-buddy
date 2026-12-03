// SPDX-License-Identifier: Apache-2.0
// Internal: the screens' draw functions and data setters (all on the UI task).
#pragma once
#include "heph_draw.h"

namespace heph {
void draw_claude();
void draw_grok();
uint32_t usage_key();
void set_summary(const char* json);
void draw_wx_today();
void draw_wx_days();
void draw_wx_rain();
void draw_wx_sun();
uint32_t wx_key();
uint32_t rain_key();
void set_weather(const char* json);
void rain_in(const uint8_t* data, size_t len);
bool rain_poll(bool visible);   // true = ask the relay for frames now
}  // namespace heph
