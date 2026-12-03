// SPDX-License-Identifier: Apache-2.0
// Drawing core for the Hephaestion-style screens (ported from the Grok sphere's faces.cpp).
//
// Layout is in the sphere's 360 x 360 design space (centre 180,180); everything is drawn into a 480 x 480 RGB565
// buffer at K = 4/3, so positions, radii and stroke widths are written exactly as on the sphere. Fonts and sprites
// are baked at 4/3 size (tools/make_heph_assets.py); text widths are reported back in design units.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "heph_assets.h"

namespace heph {

constexpr int PW = 480;              // pixels
constexpr int W = 360;               // design units
constexpr float K = 480.f / 360.f;
constexpr float CX = 180, CY = 180;  // design centre

extern uint16_t* fb;                 // PW * PW, the screen being drawn
extern float gA;                     // global opacity for poly(), line() and rrect()

struct P { float x, y; };
struct Box { float x0, y0, x1, y1; };

inline uint16_t c565(uint8_t r, uint8_t g, uint8_t b) { return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); }
inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
uint32_t millis();
void cpy(char* d, const char* s, size_t n);

void blend(int x, int y, uint16_t c, float a);              // pixel space
void poly(const P* p, int n, uint16_t c, float grow = 0);   // convex, n <= 8
void line(float ax, float ay, float bx, float by, float w, uint16_t c);
void disc(float cx, float cy, float r, uint16_t c);
void rrect(float x0, float y0, float x1, float y1, float r, uint16_t c);
void arc_band(float r0, float r1, float deg, uint16_t c);   // from 12 o'clock clockwise to deg
void wx_arc(float r0, float r1, float a0, float a1, uint16_t c, float alpha = 1.f);   // degrees from 12, -180..180
void wx_blob(float cx, float cy, float rx, float ry, uint16_t col, float alpha);
void dir(float deg, float& ux, float& uy);
void fill(uint16_t c);
void darken_rows(float y0, float y1, float a0, float a1);   // fade to black from a0 at y0 to a1 at y1 (design)

// Text. Digit fonts (fb_big, fg_big) carry "0123456789:.-" only; the rest are ASCII 32..126 plus
// \x7f (middle dot) and \x80 (arrow).
int  glyph_index(char ch);
int  ga(char c);
void text(const FaceFont& f, const char* s, float cx, float cy, uint16_t c);              // digits, centred
float numw(const FaceFont& f, const char* s);                                               // digits width (design)
float ta_w(const FaceFont& f, const char* s);                                               // ASCII width (design)
void ta(const FaceFont& f, const char* s, float x, float y, uint16_t c, int align = 0, float maxw = 0);   // -1 left, 0 centre, 1 right
void ta_tr(const FaceFont& f, const char* s, float cx, float cy, uint16_t c, float tr);    // small caps, tracked, centred
float ta_tr_w(const FaceFont& f, const char* s, float tr);
void tk(const FaceFont& f, const char* s, float cx, float cy, uint16_t c);                 // house label style
void sprite(const FaceSprite& s, float cx, float cy, uint16_t c);
int  wrap_lines(const FaceFont& f, const char* s, float maxw, char out[][64], int maxLines);

// Grounds
void tm_2049(int key);   // 0 orange dust, 1 teal night, 2 magenta, 3 teal-green, 4 red dust
bool cached_ground(int slot, int key);   // copy a cached ground into fb; false = draw it, then call save_ground
void save_ground(int slot, int key);

}  // namespace heph
