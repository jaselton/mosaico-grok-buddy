// SPDX-License-Identifier: Apache-2.0
// Weather pages from the sphere: next 24 hours, ten days, rain radar, sun and air. Each sits on a sky painted for
// the conditions now. Data: the relay's GET /weather (d10, h24, sa, now) and GET /rain (binary frames).
#include "heph_faces.h"

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"

namespace heph {

enum { SKY_CLEAR, SKY_PARTLY, SKY_CLOUD, SKY_FOG, SKY_RAIN, SKY_SNOW, SKY_STORM };
struct WxDay { int8_t dow, code, pop, wind; int16_t hi, lo; };
static WxDay wxD[10]; static int wxDn = 0;
static int16_t wxHt[24]; static int8_t wxHp[24]; static int wxH0 = 0, wxH24n = 0;
static int wxSr = -1, wxSs = -1, wxMoon = -1, wxUv10 = -1, wxAqi = -1;
static int wxCode = -1, wxDay = 1;
static uint32_t wxSeq = 0;

// Rain radar: up to six 64 x 64 RGB565 frames (0 = nothing), in PSRAM.
static const int RG = 64, RFR = 6;
struct RainPlace { char n[12]; int16_t x, y; };
static uint16_t* rainPx = nullptr; static uint32_t rainAt[RFR]; static int rainN = 0;
static RainPlace rainPlace[8]; static int rainPlaceN = 0;
static bool rainHave = false; static uint32_t rainGotMs = 0, rainAskedMs = 0, rainSeq = 0;
// Written on the relay task, swapped in on the UI task.
static uint8_t* rainIn = nullptr; static size_t rainInLen = 0; static bool rainInNew = false, rainInFail = false;
static portMUX_TYPE rainLock = portMUX_INITIALIZER_UNLOCKED;
static const size_t RAIN_MAX = 2 + 8 * 16 + RFR * (4 + RG * RG * 2);

static int wx_kind(int code) {
  if (code <= 0) return SKY_CLEAR; if (code <= 2) return SKY_PARTLY; if (code == 3) return SKY_CLOUD; if (code == 45 || code == 48) return SKY_FOG;
  if (code >= 95) return SKY_STORM; if ((code >= 71 && code <= 77) || code == 85 || code == 86) return SKY_SNOW; return SKY_RAIN;
}

static void wt_ring(float cx, float cy, float r, float t, uint16_t c) {       // hollow ring, stroke t
  cx *= K; cy *= K; r *= K; t *= K;
  for (int y = (int)(cy - r - t - 1); y <= (int)(cy + r + t + 1); y++) for (int x = (int)(cx - r - t - 1); x <= (int)(cx + r + t + 1); x++) {
    float dx = x + 0.5f - cx, dy = y + 0.5f - cy; blend(x, y, c, clamp01(t / 2 + 0.5f - fabsf(sqrtf(dx * dx + dy * dy) - r)) * gA);
  }
}

static void ta_halo(const FaceFont& f, const char* s, float x, float y, uint16_t c, int align) {   // text with a black halo
  static const int8_t o[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};
  for (auto& d : o) ta(f, s, x + d[0] * 1.5f, y + d[1] * 1.5f, 0, align);
  ta(f, s, x, y, c, align);
}

static void wx_scene(int code, bool day) {
  static const uint8_t G[7][2][2][3] = {
    {{{6, 10, 30}, {24, 34, 76}},    {{24, 92, 178}, {96, 160, 222}}},
    {{{10, 14, 34}, {34, 42, 78}},   {{44, 100, 170}, {118, 162, 206}}},
    {{{24, 28, 36}, {54, 60, 70}},   {{74, 84, 98}, {122, 132, 144}}},
    {{{30, 34, 40}, {64, 70, 78}},   {{98, 106, 114}, {146, 152, 158}}},
    {{{14, 20, 30}, {40, 50, 66}},   {{40, 52, 70}, {78, 92, 112}}},
    {{{30, 38, 52}, {78, 90, 106}},  {{86, 100, 120}, {156, 168, 182}}},
    {{{16, 14, 28}, {44, 40, 62}},   {{30, 28, 48}, {66, 62, 88}}}};
  int k = wx_kind(code); const uint8_t* top = G[k][day ? 1 : 0][0]; const uint8_t* bot = G[k][day ? 1 : 0][1];
  for (int y = 0; y < PW; y++) { float t = y / (float)(PW - 1); t = t * t * (3 - 2 * t);
    uint16_t col = c565((uint8_t)(top[0] + (bot[0] - top[0]) * t), (uint8_t)(top[1] + (bot[1] - top[1]) * t), (uint8_t)(top[2] + (bot[2] - top[2]) * t));
    uint16_t* row = fb + y * PW; for (int x = 0; x < PW; x++) row[x] = col; }
  uint32_t seed = 0x9E3779B9u ^ (uint32_t)(k * 7919);
  auto rnd = [&]() -> int { seed = seed * 1664525u + 1013904223u; return (int)((seed >> 8) & 0xFFFF); };
  const uint16_t WHITE = c565(255, 255, 255);
  if (!day && (k == SKY_CLEAR || k == SKY_PARTLY)) {
    for (int i = 0; i < (k == SKY_CLEAR ? 90 : 45); i++) { int x = (int)((rnd() % W) * K), y = (int)((rnd() % 210) * K); float a = 0.25f + (rnd() % 60) / 100.f, r = 0.6f + (rnd() % 10) / 12.f;
      for (int yy = -1; yy <= 1; yy++) for (int xx = -1; xx <= 1; xx++) blend(x + xx, y + yy, WHITE, a * clamp01(r - hypotf(xx, yy) * 0.8f)); }
    wx_blob(262, 78, 70, 70, c565(200, 210, 240), 0.22f); disc(262, 78, 15, c565(232, 236, 246)); disc(269, 73, 13.5f, c565(20, 28, 62));
  }
  if (day && (k == SKY_CLEAR || k == SKY_PARTLY)) {
    wx_blob(262, 76, 150, 150, c565(255, 244, 210), 0.42f); wx_blob(262, 76, 46, 46, c565(255, 250, 230), 0.8f); disc(262, 76, 17, c565(255, 246, 214));
  }
  if (k == SKY_PARTLY || k == SKY_CLOUD || k == SKY_RAIN || k == SKY_SNOW || k == SKY_STORM) {
    uint16_t cc = day ? (k == SKY_PARTLY ? c565(250, 252, 255) : c565(196, 204, 214)) : c565(110, 120, 140);
    float a = k == SKY_PARTLY ? 0.5f : 0.36f; int n = k == SKY_PARTLY ? 4 : 8;
    for (int i = 0; i < n; i++) { float cx = 30 + rnd() % 300, cy = 30 + rnd() % (k == SKY_PARTLY ? 90 : 150), rx = 60 + rnd() % 70;
      wx_blob(cx, cy, rx, rx * 0.42f, cc, a); wx_blob(cx - rx * 0.3f, cy - rx * 0.16f, rx * 0.5f, rx * 0.3f, cc, a); wx_blob(cx + rx * 0.25f, cy - rx * 0.2f, rx * 0.45f, rx * 0.3f, cc, a); }
  }
  if (k == SKY_FOG) for (int i = 0; i < 9; i++) wx_blob(40 + rnd() % 280, 40 + i * 34, 150 + rnd() % 80, 14, c565(226, 230, 234), 0.22f);
  if (k == SKY_RAIN || k == SKY_STORM) { gA = 0.34f;
    for (int i = 0; i < 90; i++) { float x = rnd() % 380 - 10, y = rnd() % W, L = 10 + rnd() % 10; line(x, y, x - L * 0.32f, y + L, 1.3f, c565(170, 200, 240)); }
    gA = 1.f; }
  if (k == SKY_SNOW) for (int i = 0; i < 90; i++) { float x = rnd() % W, y = rnd() % W, r = 1.2f + (rnd() % 14) / 10.f; wx_blob(x, y, r + 1.5f, r + 1.5f, WHITE, 0.85f); }
  for (int y = (int)(170 * K); y < PW; y++) { float a = clamp01((y / K - 170) / 120.f) * 0.38f; for (int x = 0; x < PW; x++) blend(x, y, 0, a); }
}

static void wx_cloud(float x, float y, float s, uint16_t col) {
  disc(x - 9 * s, y + 3 * s, 8 * s, col); disc(x + 1 * s, y - 4 * s, 11 * s, col); disc(x + 11 * s, y + 3 * s, 7.5f * s, col); rrect(x - 16 * s, y + 1 * s, x + 18 * s, y + 11 * s, 5 * s, col);
}
static void wx_icon(float x, float y, int code, bool day, float s) {
  const uint16_t SUN = c565(255, 200, 60), MOON = c565(232, 236, 246), CLD = c565(226, 230, 238), RAIN = c565(140, 196, 255), WHITE = c565(255, 255, 255);
  auto orb = [&](float ox, float oy, float r) {
    if (day) { disc(ox, oy, r, SUN); for (int k = 0; k < 8; k++) { float ux, uy; dir(k * 45.f, ux, uy); line(ox + ux * (r + 3 * s), oy + uy * (r + 3 * s), ox + ux * (r + 7 * s), oy + uy * (r + 7 * s), 2.0f * s + 0.6f, SUN); } }
    else { int cxp = (int)((ox + r * 0.5f) * K), cyp = (int)((oy - r * 0.35f) * K);
           uint16_t under = fb[(cyp < 0 ? 0 : cyp >= PW ? PW - 1 : cyp) * PW + (cxp < 0 ? 0 : cxp >= PW ? PW - 1 : cxp)];
           disc(ox, oy, r, MOON); disc(ox + r * 0.45f, oy - r * 0.3f, r * 0.85f, under); }
  };
  int k = wx_kind(code);
  if (k == SKY_CLEAR) { orb(x, y, 11 * s); return; }
  if (k == SKY_PARTLY) { orb(x + 9 * s, y - 6 * s, 8 * s); wx_cloud(x - 3 * s, y + 4 * s, s, CLD); return; }
  if (k == SKY_CLOUD) { wx_cloud(x, y, s, CLD); return; }
  if (k == SKY_FOG) { for (int i = 0; i < 3; i++) line(x - 15 * s, y - 8 * s + i * 8 * s, x + 15 * s, y - 8 * s + i * 8 * s, 2.6f * s + 0.4f, CLD); return; }
  wx_cloud(x, y - 5 * s, s, CLD);
  if (k == SKY_STORM) { P b1[3] = {{x + 3 * s, y + 6 * s}, {x - 6 * s, y + 17 * s}, {x + 1 * s, y + 17 * s}}; P b2[3] = {{x + 1 * s, y + 15 * s}, {x + 8 * s, y + 15 * s}, {x - 3 * s, y + 28 * s}}; poly(b1, 3, SUN); poly(b2, 3, SUN); return; }
  for (int i = -1; i <= 1; i++) { float px = x + i * 10 * s;
    if (k == SKY_SNOW) disc(px, y + 15 * s, 2.2f * s + 0.6f, WHITE); else line(px + 2 * s, y + 9 * s, px - 3 * s, y + 19 * s, 2.0f * s + 0.6f, RAIN); }
}

static void wx_page_ground(const char* title) {
  wx_scene(wxCode, wxDay != 0);
  gA = 0.5f; rrect(CX - 150, 22, CX + 150, 318, 40, 0); gA = 1.f;
  ta_tr(fb_sm, title, CX, 38, c565(214, 222, 234), 2.4f);
}
static void wx_hour_label(char* b, size_t n, int hr) { int h = hr % 12; snprintf(b, n, "%d%s", h ? h : 12, hr % 24 < 12 ? "a" : "p"); }
static void wx_deg(const FaceFont& f, int v, float x, float y, uint16_t c) {
  char b[8]; snprintf(b, sizeof b, "%d", v); float w = ta_w(f, b); ta(f, b, x, y, c, 0);
  float rr = &f == &fb_lt ? 3.0f : 2.2f; wt_ring(x + w / 2.f + rr + 2, y - (&f == &fb_lt ? 8 : 5), rr, 1.3f, c);
}

void draw_wx_today() {                          // next 24 hours: temperature curve over rain-chance bars
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(214, 222, 234), RAIN = c565(130, 190, 255);
  wx_page_ground("NEXT 24 HOURS");
  if (wxH24n < 2) { tk(fb_md, "Waiting for the hours", CX, 176, SOFT); return; }
  int lo = 999, hi = -999, ilo = 0, ihi = 0, pmax = 0;
  for (int i = 0; i < wxH24n; i++) { if (wxHt[i] < lo) { lo = wxHt[i]; ilo = i; } if (wxHt[i] > hi) { hi = wxHt[i]; ihi = i; } if (wxHp[i] > pmax) pmax = wxHp[i]; }
  const float X0 = CX - 118, X1 = CX + 118, step = (X1 - X0) / (wxH24n - 1), YT = 96, YB = 176, BASE = 262;
  auto ty = [&](int t) { return hi == lo ? (YT + YB) / 2 : YB - (YB - YT) * (t - lo) / (float)(hi - lo); };
  gA = 0.25f; line(X0, BASE + 1, X1, BASE + 1, 1.0f, WHITE); gA = 1.f;
  for (int i = 0; i < wxH24n; i++) if (wxHp[i] > 0) { float x = X0 + step * i, h = 46.f * wxHp[i] / 100.f; gA = 0.85f; rrect(x - 3.2f, BASE - h, x + 3.2f, BASE, 2, RAIN); gA = 1.f; }
  for (int i = 1; i < wxH24n; i++) line(X0 + step * (i - 1), ty(wxHt[i - 1]), X0 + step * i, ty(wxHt[i]), 2.6f, WHITE);
  disc(X0 + step * ihi, ty(hi), 4.5f, WHITE); disc(X0 + step * ilo, ty(lo), 4.5f, WHITE);
  { float x = X0 + step * ihi; if (x < X0 + 14) x = X0 + 14; if (x > X1 - 14) x = X1 - 14; wx_deg(fb_md, hi, x, ty(hi) - 17, WHITE); }
  { float x = X0 + step * ilo; if (x < X0 + 14) x = X0 + 14; if (x > X1 - 14) x = X1 - 14; wx_deg(fb_md, lo, x, ty(lo) + 18, SOFT); }
  char b[40];
  for (int i = 0; i < wxH24n; i += 6) { wx_hour_label(b, sizeof b, wxH0 + i); ta(fb_sm, b, X0 + step * i, 278, SOFT, i == 0 ? -1 : 0); gA = 0.3f; line(X0 + step * i, BASE - 48, X0 + step * i, BASE, 1.0f, WHITE); gA = 1.f; }
  if (pmax >= 5) snprintf(b, sizeof b, "Rain chance up to %d%%", pmax); else snprintf(b, sizeof b, "No rain expected");
  ta_tr(fb_sm, b, CX, 300, pmax >= 5 ? RAIN : SOFT, 0.9f);
}

void draw_wx_days() {                           // ten days: day, sky, rain %, high, low
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(214, 222, 234), RAIN = c565(130, 190, 255);
  wx_page_ground("NEXT 10 DAYS");
  if (!wxDn) { tk(fb_md, "Waiting for the forecast", CX, 176, SOFT); return; }
  static const char* const DN[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  char b[16];
  for (int i = 0; i < wxDn; i++) { float y = 64 + 25.5f * i; const WxDay& d = wxD[i];
    ta(fb_md, i == 0 ? "Today" : DN[(d.dow % 7 + 7) % 7], CX - 112, y, WHITE, -1);
    wx_icon(CX - 28, y, d.code, true, 0.5f);
    if (d.pop >= 20) { snprintf(b, sizeof b, "%d%%", d.pop); ta(fb_sm, b, CX + 12, y, RAIN, 0); }
    snprintf(b, sizeof b, "%d", d.hi); ta(fb_md, b, CX + 72, y, WHITE, 1);
    snprintf(b, sizeof b, "%d", d.lo); ta(fb_md, b, CX + 112, y, SOFT, 1);
  }
}

static int rain_frame() {   // the loop: each frame 650 ms, holding on the newest for three beats
  if (!rainPx || rainN <= 0) return -1;
  int k = (millis() / 650) % (rainN + 3); return k >= rainN ? rainN - 1 : k;
}

void draw_wx_rain() {                           // about 80 miles each way, the last hour as a loop
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(170, 186, 204), GRID = c565(120, 150, 180);
  fill(c565(7, 12, 20));
  const float MI = 2.2097f;                     // design px per mile (zoom-7 tile, 256 px across the 360 design px)
  const int fr = rain_frame();
  if (fr >= 0) {
    const uint16_t* g = rainPx + fr * RG * RG;
    for (int y = 0; y < PW; y++) for (int x = 0; x < PW; x++) {
      float ux = (x + 0.5f) / K, uy = (y + 0.5f) / K, dx = ux - CX, dy = uy - CY; if (dx * dx + dy * dy > 180.f * 180.f) continue;
      float gx = ux * RG / W - 0.5f, gy = uy * RG / W - 0.5f;
      int x0 = (int)floorf(gx), y0 = (int)floorf(gy); float fx = gx - x0, fy = gy - y0;
      float cov = 0, r = 0, gg = 0, b = 0;
      for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
        int cx = x0 + i, cy = y0 + j; if (cx < 0 || cy < 0 || cx >= RG || cy >= RG) continue;
        uint16_t c = g[cy * RG + cx]; if (!c) continue;
        float w = (i ? fx : 1 - fx) * (j ? fy : 1 - fy); cov += w; r += w * ((c >> 11) & 31); gg += w * ((c >> 5) & 63); b += w * (c & 31);
      }
      if (cov < 0.02f) continue;
      blend(x, y, (uint16_t)(((int)(r / cov) << 11) | ((int)(gg / cov) << 5) | (int)(b / cov)), cov > 1 ? 0.9f : cov * 0.9f);
    }
  }
  wx_arc(30 * MI - 0.6f, 30 * MI + 0.6f, -180.1f, 180.1f, GRID, 0.45f); wx_arc(60 * MI - 0.6f, 60 * MI + 0.6f, -180.1f, 180.1f, GRID, 0.45f);
  ta_halo(fb_sm, "30 mi", CX + 30 * MI * 0.7071f + 4, CY - 30 * MI * 0.7071f - 4, GRID, -1);
  ta_halo(fb_sm, "60 mi", CX + 60 * MI * 0.7071f + 2, CY - 60 * MI * 0.7071f - 2, GRID, -1);
  for (int i = 0; i < rainPlaceN; i++) { float x = CX + rainPlace[i].x, y = CY + rainPlace[i].y; disc(x, y, 2.4f, SOFT); ta_halo(fb_sm, rainPlace[i].n, x, y + 11, SOFT, 0); }
  disc(CX, CY, 5.5f, 0); disc(CX, CY, 3.8f, WHITE);
  ta_halo(fb_sm, "RAIN RADAR", CX, 38, WHITE, 0);
  char b[32];
  if (!rainHave) ta_halo(fb_md, "Loading radar...", CX, 292, WHITE, 0);
  else if (rainN == 0) ta_halo(fb_md, "Radar unavailable", CX, 292, WHITE, 0);
  else if (fr >= 0) {
    time_t t = rainAt[fr]; struct tm lt; localtime_r(&t, &lt); int h = lt.tm_hour % 12;
    snprintf(b, sizeof b, "%d:%02d %s", h ? h : 12, lt.tm_min, lt.tm_hour < 12 ? "AM" : "PM"); ta_halo(fb_md, b, CX, 292, WHITE, 0);
    bool anyAll = false; for (int i = 0; i < rainN * RG * RG && !anyAll; i++) anyAll = rainPx[i] != 0;
    if (!anyAll) ta_halo(fb_sm, "No rain within 80 miles", CX, 312, SOFT, 0);
    else { float w = 60.f, x0 = CX - w / 2; gA = 0.3f; line(x0, 310, x0 + w, 310, 2.0f, WHITE); gA = 1.f; line(x0, 310, x0 + w * (fr + 1) / rainN, 310, 2.0f, WHITE); }
  }
}

void draw_wx_sun() {                            // sunrise to sunset on an arc, the moon, UV index, air quality
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(214, 222, 234), SUN = c565(255, 200, 60);
  wx_page_ground("SUN AND AIR");
  char b[40];
  const float R = 104;
  wx_arc(R - 1, R + 1, -90, 90, WHITE, 0.3f);
  gA = 0.3f; line(CX - R - 14, CY, CX + R + 14, CY, 1.0f, WHITE); gA = 1.f;
  time_t now = time(nullptr); struct tm tt; localtime_r(&now, &tt);
  if (wxSr >= 0 && wxSs > wxSr) {
    int nowM = tt.tm_hour * 60 + tt.tm_min; float f = (nowM - wxSr) / (float)(wxSs - wxSr);
    if (f > 0 && f < 1) { float a = -90 + 180 * f, ux, uy; wx_arc(R - 2, R + 2, -90, a, SUN, 0.95f); dir(a, ux, uy); disc(CX + ux * R, CY + uy * R, 11, 0); disc(CX + ux * R, CY + uy * R, 8.5f, SUN); }
    auto clk = [&](int m) { int h = (m / 60) % 12; snprintf(b, sizeof b, "%d:%02d %s", h ? h : 12, m % 60, m < 720 ? "AM" : "PM"); };
    clk(wxSr); ta(fb_sm, b, CX - R, CY + 14, SOFT, 0); clk(wxSs); ta(fb_sm, b, CX + R, CY + 14, SOFT, 0);
    int dl = wxSs - wxSr; snprintf(b, sizeof b, "%dh %02dm of daylight", dl / 60, dl % 60); ta_tr(fb_sm, b, CX, CY - 12, SOFT, 0.8f);
  }
  if (wxMoon >= 0) {                            // the moon as it looks tonight (northern hemisphere)
    float p = wxMoon / 100.f, ct = cosf(2 * (float)M_PI * p), mr = 17 * K, mx = CX * K, my = 118 * K;
    const uint16_t LIT = c565(236, 234, 218), DARK = c565(46, 52, 66);
    for (int y = (int)(my - mr - 1); y <= (int)(my + mr + 1); y++) for (int x = (int)(mx - mr - 1); x <= (int)(mx + mr + 1); x++) {
      float nx = (x + 0.5f - mx) / mr, ny = (y + 0.5f - my) / mr, d2 = nx * nx + ny * ny; if (d2 > 1.08f) continue;
      float limb = sqrtf(fmaxf(0, 1 - ny * ny)); bool lit = p < 0.5f ? nx > ct * limb : nx < -ct * limb;
      blend(x, y, lit ? LIT : DARK, clamp01((1 - sqrtf(d2)) * mr + 0.5f));
    }
    const char* nm = p < 0.03f || p > 0.97f ? "New moon" : p < 0.22f ? "Waxing crescent" : p < 0.28f ? "First quarter" : p < 0.47f ? "Waxing gibbous"
                   : p < 0.53f ? "Full moon" : p < 0.72f ? "Waning gibbous" : p < 0.78f ? "Last quarter" : "Waning crescent";
    ta_tr(fb_sm, nm, CX, 148, WHITE, 0.8f);
  }
  auto col = [&](float x, const char* title, int val, const char* word, uint16_t c) {
    ta_tr(fb_sm, title, x, 222, SOFT, 0.8f);
    if (val < 0) { ta(fb_lt, "-", x, 250, SOFT, 0); return; }
    snprintf(b, sizeof b, "%d", val); ta(fb_lt, b, x, 250, WHITE, 0);
    float w = ta_tr_w(fb_sm, word, 0.8f); disc(x - w / 2 - 8, 277, 3.5f, c); ta_tr(fb_sm, word, x + 2, 277, WHITE, 0.8f);
  };
  const uint16_t GRN = c565(96, 210, 120), YEL = c565(250, 210, 70), ORG = c565(255, 150, 60), RED = c565(255, 84, 70), PUR = c565(190, 120, 255);
  int uv = wxUv10 < 0 ? -1 : (wxUv10 + 5) / 10;
  col(CX - 62, "UV index", uv, uv < 3 ? "Low" : uv < 6 ? "Moderate" : uv < 8 ? "High" : uv < 11 ? "Very high" : "Extreme", uv < 3 ? GRN : uv < 6 ? YEL : uv < 8 ? ORG : uv < 11 ? RED : PUR);
  col(CX + 62, "Air quality", wxAqi, wxAqi <= 50 ? "Good" : wxAqi <= 100 ? "Moderate" : wxAqi <= 150 ? "Sensitive" : wxAqi <= 200 ? "Unhealthy" : "Very poor",
      wxAqi <= 50 ? GRN : wxAqi <= 100 ? YEL : wxAqi <= 150 ? ORG : wxAqi <= 200 ? RED : PUR);
}

uint32_t wx_key() { return wxSeq * 131u + (uint32_t)(time(nullptr) / 60); }
uint32_t rain_key() { return rainSeq * 977u + (uint32_t)(rain_frame() + 1) + 13u * (uint32_t)(time(nullptr) / 60); }

// ---------------------------------------------------------------- data
static double num(const cJSON* v, double dflt = -1) { return cJSON_IsNumber(v) ? v->valuedouble : dflt; }

void set_weather(const char* json) {
  cJSON* root = cJSON_Parse(json);
  if (!root) return;
  const cJSON* now = cJSON_GetObjectItemCaseSensitive(root, "now");
  if (cJSON_IsObject(now)) { wxCode = (int)num(cJSON_GetObjectItemCaseSensitive(now, "c")); wxDay = (int)num(cJSON_GetObjectItemCaseSensitive(now, "d"), 1); }
  const cJSON* d10 = cJSON_GetObjectItemCaseSensitive(root, "d10");
  if (cJSON_IsArray(d10)) {
    int n = 0; const cJSON* row;
    cJSON_ArrayForEach(row, d10) { if (n >= 10 || cJSON_GetArraySize(row) < 6) break;
      auto at = [&](int i) { return (int)num(cJSON_GetArrayItem(row, i), 0); };
      int w = at(5); wxD[n++] = {(int8_t)at(0), (int8_t)at(1), (int8_t)at(4), (int8_t)(w > 120 ? 120 : w), (int16_t)at(2), (int16_t)at(3)}; }
    wxDn = n;
  }
  const cJSON* h24 = cJSON_GetObjectItemCaseSensitive(root, "h24");
  if (cJSON_IsObject(h24)) {
    wxH0 = (int)num(cJSON_GetObjectItemCaseSensitive(h24, "h0"), 0);
    const cJSON* t = cJSON_GetObjectItemCaseSensitive(h24, "t"); const cJSON* p = cJSON_GetObjectItemCaseSensitive(h24, "p");
    int n = cJSON_GetArraySize(t); if (n > 24) n = 24; if (cJSON_GetArraySize(p) < n) n = cJSON_GetArraySize(p);
    for (int i = 0; i < n; i++) { wxHt[i] = (int16_t)num(cJSON_GetArrayItem(t, i), 0); int v = (int)num(cJSON_GetArrayItem(p, i), 0); wxHp[i] = (int8_t)(v < 0 ? 0 : v > 100 ? 100 : v); }
    wxH24n = n;
  }
  const cJSON* sa = cJSON_GetObjectItemCaseSensitive(root, "sa");
  if (cJSON_IsArray(sa) && cJSON_GetArraySize(sa) >= 5) {
    wxSr = (int)num(cJSON_GetArrayItem(sa, 0)); wxSs = (int)num(cJSON_GetArrayItem(sa, 1)); wxMoon = (int)num(cJSON_GetArrayItem(sa, 2));
    wxUv10 = (int)num(cJSON_GetArrayItem(sa, 3)); wxAqi = (int)num(cJSON_GetArrayItem(sa, 4));
  }
  cJSON_Delete(root);
  wxSeq++;
}

// Relay task: copy the reply; the UI tick parses it.
void rain_in(const uint8_t* data, size_t len) {
  if (!rainIn) rainIn = (uint8_t*)heap_caps_malloc(RAIN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!rainIn) return;
  portENTER_CRITICAL(&rainLock);
  if (data && len >= 2 && len <= RAIN_MAX) { memcpy(rainIn, data, len); rainInLen = len; rainInFail = false; }
  else rainInFail = true;
  rainInNew = true;
  portEXIT_CRITICAL(&rainLock);
}

// UI task: take a finished reply; ask for a new one while the page shows and the frames are over 5 minutes old.
bool rain_poll(bool visible) {
  bool fresh = false, fail = false; size_t len = 0;
  portENTER_CRITICAL(&rainLock);
  if (rainInNew) { rainInNew = false; fresh = true; fail = rainInFail; len = rainInLen; }
  portEXIT_CRITICAL(&rainLock);
  if (fresh) {
    rainHave = true; rainGotMs = millis();
    if (fail) { if (!rainPx) rainN = 0; }
    else {
      if (!rainPx) rainPx = (uint16_t*)heap_caps_malloc(RFR * RG * RG * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      const uint8_t* p = rainIn; int nf = p[0], np = p[1]; size_t o = 2;
      rainPlaceN = 0;
      for (int i = 0; i < np && o + 16 <= len; i++, o += 16) {
        if (rainPlaceN < 8) { RainPlace& rp = rainPlace[rainPlaceN++]; memcpy(rp.n, p + o, 11); rp.n[11] = 0;
          rp.x = (int16_t)(p[o + 12] | p[o + 13] << 8); rp.y = (int16_t)(p[o + 14] | p[o + 15] << 8); }
      }
      int n = 0;
      for (int i = 0; i < nf && o + 4 + RG * RG * 2 <= len && rainPx; i++, o += 4 + RG * RG * 2) {
        if (n >= RFR) break;
        rainAt[n] = (uint32_t)(p[o] | p[o + 1] << 8 | p[o + 2] << 16 | (uint32_t)p[o + 3] << 24);
        memcpy(rainPx + n * RG * RG, p + o + 4, RG * RG * 2); n++;
      }
      rainN = n;
    }
    rainSeq++;
  }
  const uint32_t now = millis();
  if (visible && (!rainHave || now - rainGotMs > 5 * 60000) && (!rainAskedMs || now - rainAskedMs > 30000)) { rainAskedMs = now; return true; }
  return false;
}

}  // namespace heph
