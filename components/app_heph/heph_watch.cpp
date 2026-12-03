// SPDX-License-Identifier: Apache-2.0
// Watch faces and the cockpit timer from the spheres: the Titanium tri-register chronograph (Hephaestion) and the
// dive chronograph (Charlie), on dial art baked at 480 (tools/make_heph_assets.py), and the three-mode timer
// screen on a 2049 ground. Its countdown is the board's own timer (app_alarm: voice timers, the ring) and its
// interval mode runs the workout engine (beeps); the stopwatch is shared with the two faces' chronograph registers.
#include "heph_faces.h"

#include <sys/time.h>

#include "app_alarm.h"
#include "app_workout.h"

namespace heph {

// ---------------------------------------------------------------- beat clock and chronograph
// Seconds hands step BPS times a second, like a 21,600 bph automatic movement.
static const int BPS = 6;
static int64_t beat_now() { struct timeval tv; gettimeofday(&tv, nullptr); return (int64_t)tv.tv_sec * BPS + tv.tv_usec * BPS / 1000000; }
static bool swRun = false; static uint32_t swStart = 0, swAccum = 0, swLap0 = 0, swLaps[2] = {0, 0}; static int swNLap = 0;
static uint32_t sw_ms() { return swAccum + (swRun ? millis() - swStart : 0); }
static void sw_cycle() {   // chronograph pusher: start -> stop -> reset
  if (swRun) { swAccum += millis() - swStart; swRun = false; }
  else if (swAccum) { swAccum = 0; swLap0 = 0; swNLap = 0; }
  else { swStart = millis(); swRun = true; }
}
static uint32_t watchSeq = 0;

static void decode(const uint16_t* pal, const uint8_t* idx) { for (int i = 0; i < PW * PW; i++) fb[i] = pal[idx[i]]; }

// Text turned clockwise by deg about its centre (design units).
static void text_rot(const FaceFont& f, const char* s, float cx, float cy, float deg, uint16_t col) {
  static uint8_t buf[64 * 40]; int w = 0, h = f.h < 40 ? f.h : 40;
  memset(buf, 0, sizeof buf);
  for (const char* q = s; *q; q++) { int g = glyph_index(*q); if (g < 0) continue; const uint8_t* a = f.a8 + f.g[g].off; int gw = f.g[g].w;
    if (w + gw > 64) break;
    for (int yy = 0; yy < h; yy++) for (int xx = 0; xx < gw; xx++) buf[yy * 64 + w + xx] = a[yy * gw + xx];
    w += gw; }
  cx *= K; cy *= K;
  float a = deg * (float)M_PI / 180.f, cs = cosf(a), sn = sinf(a); int R = (int)(hypotf(w, h) / 2) + 2;
  for (int y = -R; y <= R; y++) for (int x = -R; x <= R; x++) {
    float sx = x * cs + y * sn + w / 2.f - 0.5f, sy = -x * sn + y * cs + h / 2.f - 0.5f;
    if (sx < -1 || sy < -1 || sx > w || sy > h) continue;
    int x0 = (int)floorf(sx), y0 = (int)floorf(sy); float fx = sx - x0, fy = sy - y0;
    auto at = [&](int xx, int yy) -> float { return xx < 0 || yy < 0 || xx >= w || yy >= h ? 0.f : buf[yy * 64 + xx]; };
    float v = at(x0, y0) * (1 - fx) * (1 - fy) + at(x0 + 1, y0) * fx * (1 - fy) + at(x0, y0 + 1) * (1 - fx) * fy + at(x0 + 1, y0 + 1) * fx * fy;
    if (v > 1) blend((int)lroundf(cx + x - 0.5f), (int)lroundf(cy + y - 0.5f), col, v / 255.f);
  }
}

// ---------------------------------------------------------------- Titanium
static const float TI_S9X = 108, TI_S3X = 252, TI_SY = 180, TI_S6X = 180, TI_S6Y = 252, TI_SR = 55, TI_DATE_X = 270.5f, TI_DATE_Y = 270.5f;
static void ti_baton(float deg, float len, float w) {
  float ux, uy; dir(deg, ux, uy); float px = -uy, py = ux, hw = w / 2, sh = len - hw * 0.9f;
  auto at = [&](float along, float side, float ox, float oy) { return P{CX + ux * along + px * side + ox, CY + uy * along + py * side + oy}; };
  auto blade = [&](uint16_t col, float ox, float oy) {
    P q[5] = {at(-12, hw, ox, oy), at(sh, hw, ox, oy), at(len, 0, ox, oy), at(sh, -hw, ox, oy), at(-12, -hw, ox, oy)}; poly(q, 5, col); };
  auto strip = [&](float a0, float a1, uint16_t col) { float iw = hw - 1.7f;
    P q[5] = {at(a0, iw, 0, 0), at(a1, iw, 0, 0), at(a1 + iw * 0.9f, 0, 0, 0), at(a1, -iw, 0, 0), at(a0, -iw, 0, 0)}; poly(q, 5, col); };
  gA = 0.45f; blade(c565(0, 0, 0), 1.4f, 1.8f); gA = 1.f;
  blade(c565(226, 228, 232), 0, 0);
  strip(len * 0.30f, sh - 1.6f, c565(24, 25, 28));
  strip(len * 0.62f, sh - 1.6f, c565(250, 250, 246));
}
static void ti_reg_hand(float cx, float cy, float deg, uint16_t col, bool redTip) {
  float ux, uy; dir(deg, ux, uy);
  line(cx - ux * 9, cy - uy * 9, cx + ux * 45, cy + uy * 45, 2.2f, col);
  if (redTip) line(cx + ux * 30, cy + uy * 30, cx + ux * 45, cy + uy * 45, 2.2f, c565(214, 40, 32));
  disc(cx, cy, 4.0f, col);
}
static void ti_star(float cx, float cy, float rot, float r, uint16_t col) {
  P v[10]; for (int k = 0; k < 10; k++) { float a = (rot + k * 36.f) * (float)M_PI / 180.f, rr = k % 2 ? r * 0.42f : r; v[k] = {cx + sinf(a) * rr, cy - cosf(a) * rr}; }
  for (int k = 0; k < 10; k++) line(v[k].x, v[k].y, v[(k + 1) % 10].x, v[(k + 1) % 10].y, 1.8f, col);
}
void draw_titanium() {
  decode(face_ti_pal, face_ti_idx);
  time_t now = time(nullptr); struct tm lt = {}; bool have = now > 1600000000;
  if (have) localtime_r(&now, &lt); else { lt.tm_hour = 10; lt.tm_min = 9; lt.tm_mday = 1; }
  int64_t nb = beat_now(); float sec = have ? (float)((nb / BPS) % 60) + (float)(nb % BPS) / BPS : 0;
  char b[3]; snprintf(b, sizeof b, "%d", lt.tm_mday); text_rot(font_date, b, TI_DATE_X, TI_DATE_Y, 45.f, c565(20, 21, 24));
  double cs = sw_ms() / 1000.0;
  ti_reg_hand(TI_S9X, TI_SY, sec * 6.f, c565(40, 41, 44), false);
  ti_reg_hand(TI_S3X, TI_SY, (float)(fmod(cs, 60.0) * 6.0), c565(240, 240, 240), true);
  ti_reg_hand(TI_S6X, TI_S6Y, (float)(fmod(cs / 60.0, 60.0) * 6.0), c565(40, 41, 44), true);
  float minute = lt.tm_min + lt.tm_sec / 60.f;
  ti_baton((lt.tm_hour % 12) * 30.f + minute * 0.5f, 84, 9);
  ti_baton(minute * 6.f, 130, 7.5f);
  float ux, uy; float hd = (float)(fmod(cs, 10.0) * 36.0); dir(hd, ux, uy);   // 1/10 s hand: one turn in 10 s
  uint16_t steel = c565(118, 121, 128);
  line(CX - ux * 24, CY - uy * 24, CX + ux * 146, CY + uy * 146, 1.5f, steel);
  line(CX + ux * 116, CY + uy * 116, CX + ux * 146, CY + uy * 146, 1.5f, c565(214, 40, 32));
  ti_star(CX - ux * 33, CY - uy * 33, hd, 9.5f, steel);
  disc(CX, CY, 6.5f, c565(214, 216, 220)); disc(CX, CY, 2.0f, c565(60, 62, 66));
}
bool titanium_tap(float x, float y) {   // either stopwatch register: start -> stop -> reset
  if (hypotf(x - TI_S3X, y - TI_SY) > TI_SR + 2 && hypotf(x - TI_S6X, y - TI_S6Y) > TI_SR + 2) return false;
  sw_cycle(); watchSeq++; return true;
}

// ---------------------------------------------------------------- dive chronograph
static const float DV_S9X = 116, DV_S3X = 244, DV_SY = 180, DV_DATE_Y = 271;
static void arrow_hand(float deg, float shaft, float len, float sw, float hw, float tail) {
  float ux, uy; dir(deg, ux, uy); float px = -uy, py = ux;
  auto at = [&](float a, float s) { return P{CX + ux * a + px * s, CY + uy * a + py * s}; };
  uint16_t steel = c565(176, 178, 182), edge = c565(110, 112, 116), lume = c565(248, 248, 244);
  gA = 0.5f; { P q[4] = {at(-tail, sw / 2 + 1.2f), at(shaft, sw / 2 + 1.2f), at(shaft, -sw / 2 - 1.2f), at(-tail, -sw / 2 - 1.2f)};
    for (auto& v : q) { v.x += 1.4f; v.y += 1.8f; } poly(q, 4, c565(0, 0, 0)); } gA = 1.f;
  P sh[4] = {at(-tail, sw / 2), at(shaft + 1, sw / 2), at(shaft + 1, -sw / 2), at(-tail, -sw / 2)}; poly(sh, 4, steel);
  P st[4] = {at(14, sw / 2 - 1.6f), at(shaft, sw / 2 - 1.6f), at(shaft, -sw / 2 + 1.6f), at(14, -sw / 2 + 1.6f)}; poly(st, 4, lume);
  P hd[4] = {at(shaft - 3, 0), at(shaft - 1, hw / 2), at(len, 0), at(shaft - 1, -hw / 2)}; poly(hd, 4, edge);
  P hs[4] = {at(shaft - 2, 0), at(shaft - 0.2f, hw / 2 - 1.0f), at(len - 1.4f, 0), at(shaft - 0.2f, -hw / 2 + 1.0f)}; poly(hs, 4, steel);
  P hl[4] = {at(shaft + 2.0f, 0), at(shaft + 2.2f, hw / 2 - 4.2f), at(len - 7.5f, 0), at(shaft + 2.2f, -hw / 2 + 4.2f)}; poly(hl, 4, lume);
}
static void sub_hand(float cx, float cy, float deg, float len, float w, uint16_t col, bool arrow) {
  float ux, uy; dir(deg, ux, uy); float px = -uy, py = ux;
  line(cx - ux * 7, cy - uy * 7, cx + ux * len, cy + uy * len, w, col);
  if (arrow) { P q[3] = {{cx + ux * (len + 4), cy + uy * (len + 4)}, {cx + ux * (len - 5) + px * 3.4f, cy + uy * (len - 5) + py * 3.4f},
                         {cx + ux * (len - 5) - px * 3.4f, cy + uy * (len - 5) - py * 3.4f}}; poly(q, 3, col); }
  disc(cx, cy, 3.2f, col);
}
void draw_dive() {
  decode(face_dive_pal, face_dive_idx);
  time_t now = time(nullptr); struct tm t = {}; bool have = now > 1600000000;
  if (have) localtime_r(&now, &t); else { t.tm_hour = 10; t.tm_min = 9; t.tm_mday = 1; }
  int64_t nb = beat_now(); float sec = have ? (float)((nb / BPS) % 60) + (float)(nb % BPS) / BPS : 0;
  int64_t chB = (int64_t)sw_ms() * BPS / 1000;
  char b[4]; snprintf(b, sizeof b, "%d", t.tm_mday); text(font_date, b, 180, DV_DATE_Y, c565(236, 236, 234));
  uint16_t white = c565(232, 232, 230), orange = c565(255, 94, 0);
  sub_hand(DV_S9X, DV_SY, sec * 6.f, 30, 2.4f, white, false);
  int64_t chS = chB / BPS; float chMin = (float)(chS % 3600) / 60.f, chHr = (float)(chS % 43200) / 3600.f;
  sub_hand(DV_S3X, DV_SY, chHr * 30.f, 18, 3.0f, white, false);
  sub_hand(DV_S3X, DV_SY, chMin * 6.f, 26, 2.2f, orange, true);
  arrow_hand((t.tm_hour % 12) * 30.f + t.tm_min * 0.5f, 52, 82, 7.5f, 27, 14);
  arrow_hand(t.tm_min * 6.f + sec * 0.1f, 100, 128, 6.5f, 23, 16);
  float ux, uy, px, py; dir((float)(chB % (BPS * 60)) * 6.f / BPS, ux, uy); px = -uy; py = ux;   // chrono seconds, parked at 12
  line(CX - ux * 36, CY - uy * 36, CX + ux * 133, CY + uy * 133, 1.6f, white);
  { P q[4] = {{CX + ux * 84, CY + uy * 84}, {CX + ux * 92 + px * 3.6f, CY + uy * 92 + py * 3.6f}, {CX + ux * 104, CY + uy * 104},
              {CX + ux * 92 - px * 3.6f, CY + uy * 92 - py * 3.6f}}; poly(q, 4, white); }
  line(CX + ux * 118, CY + uy * 118, CX + ux * 133, CY + uy * 133, 1.8f, orange);
  { P q[3] = {{CX - ux * 22, CY - uy * 22}, {CX - ux * 34 + px * 4.2f, CY - uy * 34 + py * 4.2f}, {CX - ux * 34 - px * 4.2f, CY - uy * 34 - py * 4.2f}};
    poly(q, 3, white); }
  disc(CX, CY, 6.5f, c565(214, 216, 220)); disc(CX, CY, 2.4f, c565(60, 62, 66));
}
bool dive_tap(float x, float y) {   // either subdial: start -> stop -> reset
  if (hypotf(x - DV_S9X, y - DV_SY) > 45 && hypotf(x - DV_S3X, y - DV_SY) > 45) return false;
  sw_cycle(); watchSeq++; return true;
}
uint32_t watch_key() { return (uint32_t)beat_now() * 7u + watchSeq; }

// ---------------------------------------------------------------- cockpit timer
enum { TM_TIMER = 0, TM_WATCH, TM_CYCLE };
static int tmMode = TM_TIMER;
static uint32_t tmSet = 300;                 // countdown to start (seconds)
static bool tmDrag = false; static uint32_t tmSetBefore = 300;
static const uint16_t CYC[4][2] = {{20, 10}, {25, 5}, {45, 15}, {50, 10}};   // work / rest minutes
static int cySel = 1;
static uint32_t timerSeq = 0;
static const Box TB_PRI = {92, 252, 176, 284}, TB_SEC = {184, 252, 268, 284};
static Box tab_box(int i) { static const float TW[3] = {56, 90, 80}; float g = 3, x0 = 180 - (TW[0] + TW[1] + TW[2] + 2 * g) / 2; for (int k = 0; k < i; k++) x0 += TW[k] + g; return {x0, 86, x0 + TW[i], 110}; }
static Box chip_box(int i, int n) { float w = n == 6 ? 34 : 52, g = 5, x0 = 180 - (n * w + (n - 1) * g) / 2 + i * (w + g); return {x0, 210, x0 + w, 238}; }
static bool in_box(const Box& b, float x, float y) { return x >= b.x0 - 3 && x <= b.x1 + 3 && y >= b.y0 - 3 && y <= b.y1 + 3; }
static void fmt_hms(char* b, size_t n, uint32_t s) {
  if (s >= 3600) snprintf(b, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
  else snprintf(b, n, "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}
static void fmt_watch(char* b, size_t n, uint32_t ms) {
  if (ms >= 3600000UL) fmt_hms(b, n, ms / 1000);
  else snprintf(b, n, "%02u:%02u.%u", (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60), (unsigned)(ms / 100 % 10));
}
struct Cd { bool on, paused; int32_t left; };
static Cd cd_state() {
  app_alarm_timer_t t; Cd c = {false, false, (int32_t)tmSet * 1000};
  if (app_alarm_timer_get(&t) && t.total_s > 0 && !t.done) { c.on = t.running; c.paused = !t.running; c.left = t.remaining_ms < 0 ? 0 : t.remaining_ms; }
  return c;
}
static void tm_pill(const Box& b, const char* s, uint16_t fill, float alpha, uint16_t ink, const FaceFont& f) {
  gA = alpha; rrect(b.x0, b.y0, b.x1, b.y1, (b.y1 - b.y0) / 2, fill); gA = 1.f;
  ta_tr(f, s, (b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2 + 1, ink, &f == &fb_sm ? 1.3f : 1.6f);
}
static void tm_scene(int key) {
  if (cached_ground(4, key)) return;
  tm_2049(key);
  darken_rows(204, W, 0.f, 0.30f);
  wx_arc(152, 167, -180.1f, 180.1f, 0, 0.44f);
  for (int i = 0; i < 60; i++) { float ux, uy; dir(i * 6.f, ux, uy); bool big = i % 5 == 0;
    gA = big ? 0.55f : 0.26f; line(CX + ux * (big ? 136 : 140), CY + uy * (big ? 136 : 140), CX + ux * 146, CY + uy * 146, big ? 2.0f : 1.2f, c565(255, 255, 255)); }
  gA = 1.f;
  save_ground(4, key);
}
void draw_timer() {
  static const uint8_t ACCS[4][3] = {{255, 150, 50}, {64, 224, 232}, {255, 84, 170}, {60, 220, 190}};   // orange, teal, magenta, teal-green
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(196, 204, 216), INKB = c565(4, 10, 14), BLACK = 0;
  app_workout_state_t ws; app_workout_get(&ws);
  const bool going = app_workout_active() && ws.preset == APP_WORKOUT_CUSTOM;
  const bool rest = going && ws.phase == APP_WORKOUT_REST;
  int key = tmMode == TM_TIMER ? 0 : tmMode == TM_WATCH ? 1 : (rest ? 3 : 2);
  const uint8_t* acc = ACCS[key]; const uint16_t ACC = c565(acc[0], acc[1], acc[2]);
  tm_scene(key);
  char big[16], st[48]; uint16_t digit = WHITE;
  auto ringTo = [&](float deg) { arc_band(152, 167, deg, ACC); };
  const Cd cd = cd_state();
  if (tmMode == TM_TIMER) {
    int32_t left = cd.left; float m = left / 60000.f, deg = fminf(m, 60.f) * 6.f;
    ringTo(deg);
    if (!cd.on && !cd.paused) { float ux, uy; dir(deg, ux, uy);
      disc(CX + ux * 159.5f, CY + uy * 159.5f, 10.5f, BLACK); disc(CX + ux * 159.5f, CY + uy * 159.5f, 8.f, WHITE); }
    fmt_hms(big, sizeof big, (left + 999) / 1000);
    if (cd.on) { struct tm t; time_t e = time(nullptr) + left / 1000; localtime_r(&e, &t); int h = t.tm_hour % 12;
      snprintf(st, sizeof st, "Ends %d:%02d %s", h ? h : 12, t.tm_min, t.tm_hour < 12 ? "AM" : "PM"); }
    else if (cd.paused) { snprintf(st, sizeof st, "Paused"); digit = SOFT; }
    else snprintf(st, sizeof st, "Drag ring or pick a time");
  } else if (tmMode == TM_WATCH) {
    uint32_t ms = sw_ms(); ringTo((ms % 60000) * 0.006f);
    fmt_watch(big, sizeof big, ms); if (!swRun && !ms) digit = SOFT;
    if (swNLap) { char l[16]; fmt_watch(l, sizeof l, swLaps[0]); snprintf(st, sizeof st, "Lap %d  %s", swNLap, l); }
    else snprintf(st, sizeof st, swRun ? "Lap splits show here" : "Tap Start");
  } else {
    int32_t len = going && ws.phase_len_s > 0 ? ws.phase_len_s * 1000 : CYC[cySel][0] * 60000;
    int32_t left = going ? ws.phase_left_ms : len;
    ringTo(360.f * left / fmaxf(len, 1));
    fmt_hms(big, sizeof big, (left + 999) / 1000);
    if (going) snprintf(st, sizeof st, "%s  \x7f  round %d%s", ws.phase == APP_WORKOUT_PREP ? "Get ready" : rest ? "Rest" : "Work",
                        ws.round < 1 ? 1 : ws.round, ws.paused ? "  \x7f  paused" : "");
    else snprintf(st, sizeof st, "%u min work, %u min rest", CYC[cySel][0], CYC[cySel][1]);
  }
  static const char* MODE[3] = {"Timer", "Stopwatch", "Interval"};
  for (int i = 0; i < 3; i++) { Box b = tab_box(i); bool on = tmMode == i; tm_pill(b, MODE[i], BLACK, on ? 0.42f : 0.f, on ? WHITE : SOFT, fb_sm); }
  text(fb_big, big, 180, 150, digit);
  ta_tr(fb_sm, st, 180, 193, SOFT, 1.3f);
  if (tmMode == TM_TIMER) {
    static const uint8_t PR[6] = {1, 3, 5, 10, 15, 30};
    for (int i = 0; i < 6; i++) { Box b = chip_box(i, 6); bool on = !cd.on && !cd.paused && tmSet == PR[i] * 60u; char s[4]; snprintf(s, sizeof s, "%u", PR[i]);
      tm_pill(b, s, on ? ACC : BLACK, on ? 1.f : 0.40f, on ? INKB : WHITE, fb_md); }
  } else if (tmMode == TM_CYCLE) {
    for (int i = 0; i < 4; i++) { Box b = chip_box(i, 4); bool on = cySel == i; char s[8]; snprintf(s, sizeof s, "%u/%u", CYC[i][0], CYC[i][1]);
      tm_pill(b, s, on ? ACC : BLACK, on ? 1.f : 0.40f, on ? INKB : WHITE, fb_md); }
  } else if (swNLap > 1) { char l[16], m2[40]; fmt_watch(l, sizeof l, swLaps[1]); snprintf(m2, sizeof m2, "Lap %d  %s", swNLap - 1, l); ta_tr(fb_sm, m2, 180, 225, SOFT, 1.3f); }
  bool run = tmMode == TM_TIMER ? cd.on : tmMode == TM_WATCH ? swRun : (going && !ws.paused);
  const char* pri = tmMode == TM_TIMER ? (cd.on ? "Pause" : cd.paused ? "Resume" : "Start") : tmMode == TM_WATCH ? (swRun ? "Stop" : "Start")
                  : (going ? (ws.paused ? "Resume" : "Pause") : "Start");
  const char* sec = tmMode == TM_WATCH && swRun ? "Lap" : "Reset";
  tm_pill(TB_PRI, pri, run ? BLACK : ACC, run ? 0.42f : 1.f, run ? WHITE : INKB, fb_md);
  tm_pill(TB_SEC, sec, BLACK, 0.42f, WHITE, fb_md);
}
uint32_t timer_key() {   // tenths while the stopwatch shows, else seconds; plus any state change
  const Cd cd = cd_state(); app_workout_state_t ws; app_workout_get(&ws);
  uint32_t k = timerSeq * 977u + (uint32_t)tmMode * 13u + (uint32_t)(cd.left / 1000) * 3u + (cd.on ? 1u : 0u) + (cd.paused ? 2u : 0u)
             + (uint32_t)ws.phase_left_ms / 1000u * 5u + (uint32_t)ws.phase * 7u + (ws.paused ? 11u : 0u);
  if (tmMode == TM_WATCH) k += sw_ms() / 100u * 17u + (swRun ? 1u : 0u);
  return k;
}
bool timer_tap(float x, float y) {
  for (int i = 0; i < 3; i++) if (in_box(tab_box(i), x, y)) { tmMode = i; timerSeq++; return true; }
  const Cd cd = cd_state();
  app_workout_state_t ws; app_workout_get(&ws);
  const bool going = app_workout_active() && ws.preset == APP_WORKOUT_CUSTOM;
  if (in_box(TB_PRI, x, y)) {
    if (tmMode == TM_TIMER) { if (cd.on || cd.paused) app_alarm_timer_toggle(); else app_alarm_timer_set((int)tmSet, "Timer", true); }
    else if (tmMode == TM_WATCH) { if (swRun) { swAccum += millis() - swStart; swRun = false; } else { swStart = millis(); swRun = true; } }
    else if (going) { if (ws.paused) app_workout_resume(); else app_workout_pause(); }
    else { app_workout_plan_t p = {CYC[cySel][0] * 60, CYC[cySel][1] * 60, 99}; if (app_workout_set_custom(&p) == ESP_OK) app_workout_start(); }
    timerSeq++; return true;
  }
  if (in_box(TB_SEC, x, y)) {
    if (tmMode == TM_TIMER) app_alarm_timer_reset();
    else if (tmMode == TM_WATCH) { if (swRun) { uint32_t now = sw_ms(); swLaps[1] = swLaps[0]; swLaps[0] = now - swLap0; swLap0 = now; swNLap++; }
                                   else { swAccum = 0; swLap0 = 0; swNLap = 0; } }
    else if (going) app_workout_stop();
    timerSeq++; return true;
  }
  if (tmMode == TM_TIMER && !cd.on && !cd.paused) {
    static const uint8_t PR[6] = {1, 3, 5, 10, 15, 30};
    for (int i = 0; i < 6; i++) if (in_box(chip_box(i, 6), x, y)) { tmSet = PR[i] * 60u; timerSeq++; return true; }
  }
  if (tmMode == TM_CYCLE && !going)
    for (int i = 0; i < 4; i++) if (in_box(chip_box(i, 4), x, y)) { cySel = i; timerSeq++; return true; }
  return false;
}
// Drag round the ring to set the countdown (one turn = 60 min), only while nothing counts. The top of the ring
// (y < 70) is left to the settings pull-down.
static void tm_drag_to(float x, float y) {
  float deg = atan2f(x - CX, CY - y) * 57.2958f; if (deg < 0) deg += 360;
  int m = (int)lroundf(deg / 6), prev = tmSet / 60;
  if (prev >= 45 && m < 15) m = 60; else if (prev <= 15 && m > 45) m = 1;
  m = m < 1 ? 1 : m > 60 ? 60 : m;
  if ((uint32_t)m * 60 != tmSet) { tmSet = m * 60; timerSeq++; }
}
bool timer_drag_begin(float x, float y) {
  const Cd cd = cd_state();
  if (tmMode != TM_TIMER || cd.on || cd.paused || hypotf(x - CX, y - CY) < 128 || y < 70) return false;
  tmSetBefore = tmSet; tmDrag = true; tm_drag_to(x, y); return true;
}
void timer_drag(float x, float y) { if (tmDrag) tm_drag_to(x, y); }
void timer_drag_end(bool cancel) { if (tmDrag && cancel) tmSet = tmSetBefore; tmDrag = false; timerSeq++; }

}  // namespace heph
