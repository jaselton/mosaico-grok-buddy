// SPDX-License-Identifier: Apache-2.0
// Internal: the screens' draw functions and data setters (all on the UI task).
#pragma once
#include "heph_draw.h"

namespace heph {
void draw_claude();
void draw_grok();
uint32_t usage_key();
void set_summary(const char* json);
}  // namespace heph
