// SPDX-License-Identifier: Apache-2.0
// Claude and Grok usage screens, as on the sphere (each in its product's look on a 2049 ground).
#include "heph_faces.h"

#include "cJSON.h"

namespace heph {

static int cuH5 = -1, cuD7 = -1, cuM7 = -1; static uint32_t cuH5r = 0, cuD7r = 0, cuM7r = 0, cuAt = 0;
static int guWp = -1, guMu = 0, guMl = 0; static uint32_t guWr = 0, guMr = 0, guAt = 0;
static float voiceMin = -1, voiceUsd = -1;
static uint32_t usageSeq = 0;

static void cu_span(char* b, size_t n, uint32_t resets) {          // "4h 40m" / "3d 5h 2m" / "12m" / "now"
  time_t now = time(nullptr);
  if (!resets || now < 1600000000) { snprintf(b, n, "-"); return; }
  if ((time_t)resets <= now) { snprintf(b, n, "now"); return; }
  uint32_t m = (resets - now + 59) / 60;
  if (m >= 1440) snprintf(b, n, "%lud %luh %lum", (unsigned long)(m / 1440), (unsigned long)(m % 1440 / 60), (unsigned long)(m % 60));
  else if (m >= 60) snprintf(b, n, "%luh %lum", (unsigned long)(m / 60), (unsigned long)(m % 60));
  else snprintf(b, n, "%lum", (unsigned long)m);
}
static void cu_stale(char* b, size_t n, uint32_t at) {              // "" while fresh, else "updated 52 min ago"
  time_t now = time(nullptr); b[0] = 0;
  if (!at || now < 1600000000 || now - (time_t)at <= 45 * 60) return;
  uint32_t m = (now - at) / 60;
  if (m >= 120) snprintf(b, n, "updated %luh ago", (unsigned long)(m / 60)); else snprintf(b, n, "updated %lu min ago", (unsigned long)m);
}
// Burn rate: the percentage reached by the reset at the pace so far; -1 = no estimate.
static int cu_pace(int pct, uint32_t resets, uint32_t window) {
  time_t now = time(nullptr);
  if (pct < 0 || !resets || now < 1600000000 || (time_t)resets <= now) return -1;
  uint32_t left = resets - now; if (left >= window) return -1;
  uint32_t gone = window - left; if (gone < window / 20) return -1;
  float est = (float)pct * window / gone; return est > 999 ? 999 : (int)lroundf(est);
}
static void cu_pace_text(char* b, size_t n, const char* span, int est) {
  if (est < 0) snprintf(b, n, "%s", span); else snprintf(b, n, "%s \x7f est %d%% %s", span, est, est > 100 ? "exceeds" : "within");
}

void draw_claude() {
  const uint16_t coral = c565(255, 236, 214), ink = c565(255, 246, 232), soft = c565(240, 206, 168), kraft = c565(214, 122, 66),
                 red = c565(255, 64, 56), weekc = c565(255, 190, 110);
  if (!cached_ground(0, 0)) { tm_2049(0); save_ground(0, 0); }
  bool three = cuM7 >= 0;
  wx_arc(157, 169, -180.1f, 180.1f, 0, 0.42f); if (three) wx_arc(143, 153, -180.1f, 180.1f, 0, 0.42f); wx_arc(125, 139, -180.1f, 180.1f, 0, 0.42f);
  if (cuD7 >= 0) arc_band(157, 169, cuD7 * 3.6f, cuD7 >= 90 ? red : weekc);
  if (three) arc_band(143, 153, cuM7 * 3.6f, cuM7 >= 90 ? red : kraft);
  if (cuH5 >= 0) arc_band(125, 139, cuH5 * 3.6f, cuH5 >= 90 ? red : coral);
  sprite(spr_claude, CX, 82, coral);
  if (cuH5 < 0 && cuD7 < 0) { tk(fb_md, "Waiting for", CX, 166, ink); tk(fb_md, "usage data", CX, 186, ink); return; }
  char b[64], s2[24];
  snprintf(b, sizeof b, "%d", cuH5 < 0 ? 0 : cuH5);
  float wn = numw(fb_big, b), wp = ta_w(fb_lt, "%"), x0 = CX - (wn + 3 + wp) / 2.f;
  text(fb_big, b, x0 + wn / 2.f, 134, cuH5 >= 90 ? red : ink); ta(fb_lt, "%", x0 + wn + 3, 142, soft, -1);
  { int est = cu_pace(cuH5, cuH5r, 18000); char s3[40]; cu_span(s2, sizeof s2, cuH5r); cu_pace_text(s3, sizeof s3, s2, est);
    snprintf(b, sizeof b, "5-hour \x7f %s", s3); ta_tr(fb_sm, b, CX, 170, est > 100 ? red : soft, 0.8f); }
  gA = 0.35f; line(CX - 70, 185, CX + 70, 185, 1.0f, c565(255, 255, 255)); gA = 1.f;
  float y = three ? 203 : 213;
  auto row = [&](uint16_t key, const char* name, int pct, uint32_t resets) {
    cu_span(s2, sizeof s2, resets); snprintf(b, sizeof b, "%s  %d%%", name, pct);
    float w = ta_tr_w(fb_md, b, 1.6f);
    disc(CX - w / 2.f - 4, y, 4, key); ta_tr(fb_md, b, CX + 6, y, pct >= 90 ? red : ink, 1.6f);
    int est = cu_pace(pct, resets, 604800); cu_pace_text(b, sizeof b, s2, est); ta_tr(fb_sm, b, CX, y + 16, est > 100 ? red : soft, 0.8f);
    y += 37;
  };
  if (cuD7 >= 0) row(weekc, three ? "Week \x7f all models" : "This week", cuD7, cuD7r);
  if (three) row(kraft, "Week \x7f top model", cuM7, cuM7r);
  cu_stale(b, sizeof b, cuAt); if (b[0]) tk(fb_sm, b, CX, three ? 281 : 262, red);
}

void draw_grok() {
  const uint16_t white = c565(255, 255, 255), dim = c565(170, 204, 208), red = c565(255, 78, 64), amber = c565(255, 190, 70);
  if (!cached_ground(1, 1)) { tm_2049(1); save_ground(1, 1); }
  wx_arc(155, 169, -180.1f, 180.1f, 0, 0.42f); wx_arc(142, 148, -180.1f, 180.1f, 0, 0.42f);
  float sp = guMl > 0 ? 100.f * guMu / guMl : 0; if (sp > 100) sp = 100;
  uint16_t spc = sp >= 95 ? red : sp >= 80 ? amber : dim;
  if (guWp >= 0) arc_band(155, 169, guWp * 3.6f, guWp >= 90 ? red : white);
  if (guWp >= 0 && guMl > 0) arc_band(142, 148, sp * 3.6f, spc);
  sprite(spr_grokbot, CX, 80, white);
  if (guWp < 0) { tk(fb_md, "Waiting for", CX, 168, white); tk(fb_md, "usage data", CX, 188, white); return; }
  char b[64], s2[24];
  snprintf(b, sizeof b, "%d", guWp);
  float wn = numw(fb_big, b), wp = ta_w(fb_lt, "%"), x0 = CX - (wn + 3 + wp) / 2.f;
  text(fb_big, b, x0 + wn / 2.f, 142, guWp >= 90 ? red : white); ta(fb_lt, "%", x0 + wn + 3, 150, dim, -1);
  { int est = cu_pace(guWp, guWr, 604800); char s3[40]; cu_span(s2, sizeof s2, guWr); cu_pace_text(s3, sizeof s3, s2, est);
    snprintf(b, sizeof b, "Weekly \x7f %s", s3); ta_tr(fb_sm, b, CX, 178, est > 100 ? red : dim, 0.8f); }
  gA = 0.3f; line(CX - 70, 194, CX + 70, 194, 1.0f, white); gA = 1.f;
  if (guMl > 0) {
    snprintf(b, sizeof b, "$%d of $%d", guMu, guMl); ta_tr(fb_lt, b, CX, 214, spc == dim ? white : spc, 1.0f);
    cu_span(s2, sizeof s2, guMr); snprintf(b, sizeof b, "Extra usage \x7f resets in %s", s2); tk(fb_sm, b, CX, 234, dim);
  }
  if (voiceMin >= 0) {   // no daily voice limit on this relay: minutes and dollars today
    snprintf(b, sizeof b, "Voice %d min today \x7f $%.2f", (int)lroundf(voiceMin), voiceUsd < 0 ? 0.f : voiceUsd); tk(fb_sm, b, CX, 256, dim);
  }
  cu_stale(b, sizeof b, guAt); if (b[0]) tk(fb_sm, b, CX, 276, amber);
}

uint32_t usage_key() {   // redraw when the data changes or a minute passes (countdowns)
  return usageSeq * 131u + (uint32_t)(time(nullptr) / 60);
}

// ---------------------------------------------------------------- summary feed
static long days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long)doe - 719468;
}
static uint32_t iso(const cJSON* v) {
  int Y, M, D, h, m, s;
  if (!cJSON_IsString(v) || sscanf(v->valuestring, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6) return 0;
  return (uint32_t)(days_from_civil(Y, M, D) * 86400 + h * 3600 + m * 60 + s);
}
static double num(const cJSON* o, const char* k, double dflt = -1) {
  const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k); return cJSON_IsNumber(v) ? v->valuedouble : dflt;
}

void set_summary(const char* json) {
  cJSON* root = cJSON_Parse(json);
  if (!root) return;
  const uint32_t now = (uint32_t)time(nullptr);
  voiceMin = (float)num(root, "voice_min"); voiceUsd = (float)num(root, "voice_usd");
  const cJSON* t = cJSON_GetObjectItemCaseSensitive(root, "team");
  if (cJSON_IsObject(t)) {
    double wp = num(t, "week_pct"); guWp = wp < 0 ? -1 : (int)lround(wp > 100 ? 100 : wp);
    guWr = iso(cJSON_GetObjectItemCaseSensitive(t, "week_resets"));
    guMu = (int)lround(num(t, "month_used_usd", 0)); guMl = (int)lround(num(t, "month_limit_usd", 0));
    guMr = iso(cJSON_GetObjectItemCaseSensitive(t, "month_resets"));
    double age = num(t, "age_s", 0); guAt = now > 1600000000 ? now - (uint32_t)(age < 0 ? 0 : age) : 0;
  }
  const cJSON* c = cJSON_GetObjectItemCaseSensitive(root, "claude");
  if (cJSON_IsObject(c)) {
    cuH5 = (int)num(c, "h5"); cuH5r = (uint32_t)num(c, "h5r", 0); cuD7 = (int)num(c, "d7"); cuD7r = (uint32_t)num(c, "d7r", 0);
    cuM7 = (int)num(c, "m7"); cuM7r = (uint32_t)num(c, "m7r", 0); cuAt = (uint32_t)num(c, "at", 0);
  }
  cJSON_Delete(root);
  usageSeq++;
}

}  // namespace heph
