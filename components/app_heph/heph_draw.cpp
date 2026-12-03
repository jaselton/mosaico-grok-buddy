// SPDX-License-Identifier: Apache-2.0
// Drawing core: anti-aliased primitives in design units, drawn at 4/3 into the 480 px buffer (see heph_draw.h).
#include "heph_draw.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"

namespace heph {

uint16_t* fb = nullptr;
float gA = 1.f;

uint32_t millis() { return (uint32_t)(esp_timer_get_time() / 1000); }
void cpy(char* d, const char* s, size_t n) { strncpy(d, s ? s : "", n - 1); d[n - 1] = 0; }

void blend(int x, int y, uint16_t c, float a) {
  if ((unsigned)x >= (unsigned)PW || (unsigned)y >= (unsigned)PW || a <= 0.004f) return;
  uint16_t& d = fb[y * PW + x];
  if (a >= 0.996f) { d = c; return; }
  uint32_t k = (uint32_t)(a * 256), ik = 256 - k;
  uint32_t r = (((c >> 11) & 31) * k + ((d >> 11) & 31) * ik) >> 8;
  uint32_t g = (((c >> 5) & 63) * k + ((d >> 5) & 63) * ik) >> 8;
  uint32_t b = ((c & 31) * k + (d & 31) * ik) >> 8;
  d = (uint16_t)((r << 11) | (g << 5) | b);
}

void fill(uint16_t c) { for (int i = 0; i < PW * PW; i++) fb[i] = c; }

// Anti-aliased convex polygon: coverage from the distance to the nearest edge. grow > 0 fattens it (outlines).
void poly(const P* p0, int n, uint16_t c, float grow) {
  if (n > 8) n = 8;
  P p[8];
  for (int i = 0; i < n; i++) p[i] = {p0[i].x * K, p0[i].y * K};
  grow *= K;
  float area = 0, x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
  for (int i = 0; i < n; i++) { const P &a = p[i], &b = p[(i + 1) % n]; area += a.x * b.y - b.x * a.y;
    x0 = fminf(x0, a.x); y0 = fminf(y0, a.y); x1 = fmaxf(x1, a.x); y1 = fmaxf(y1, a.y); }
  float s = area > 0 ? 1 : -1;
  float nx[8], ny[8], nd[8];
  for (int i = 0; i < n; i++) {
    const P &a = p[i], &b = p[(i + 1) % n]; float ex = b.x - a.x, ey = b.y - a.y, L = sqrtf(ex * ex + ey * ey);
    if (L < 1e-4f) { nx[i] = ny[i] = 0; nd[i] = 1e9; continue; }
    nx[i] = -ey / L * s; ny[i] = ex / L * s; nd[i] = -(nx[i] * a.x + ny[i] * a.y);
  }
  int ix0 = (int)floorf(x0 - grow - 1), iy0 = (int)floorf(y0 - grow - 1), ix1 = (int)ceilf(x1 + grow + 1), iy1 = (int)ceilf(y1 + grow + 1);
  if (ix0 < 0) ix0 = 0; if (iy0 < 0) iy0 = 0; if (ix1 > PW - 1) ix1 = PW - 1; if (iy1 > PW - 1) iy1 = PW - 1;
  for (int y = iy0; y <= iy1; y++) for (int x = ix0; x <= ix1; x++) {
    float px = x + 0.5f, py = y + 0.5f, m = 1e9;
    for (int i = 0; i < n; i++) { float d = nx[i] * px + ny[i] * py + nd[i]; if (d < m) m = d; if (m < -grow - 1) break; }
    blend(x, y, c, clamp01(m + grow + 0.5f) * gA);
  }
}

void line(float ax, float ay, float bx, float by, float w, uint16_t c) {
  float dx = bx - ax, dy = by - ay, L = sqrtf(dx * dx + dy * dy); if (L < 1e-3f) return;
  float px = -dy / L * w / 2, py = dx / L * w / 2;
  P q[4] = {{ax + px, ay + py}, {bx + px, by + py}, {bx - px, by - py}, {ax - px, ay - py}}; poly(q, 4, c);
}

void disc(float cx, float cy, float r, uint16_t c) {
  cx *= K; cy *= K; r *= K;
  for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++) for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
    float dx = x + 0.5f - cx, dy = y + 0.5f - cy; blend(x, y, c, clamp01(r - sqrtf(dx * dx + dy * dy) + 0.5f));   // as on the sphere: ignores gA
  }
}

void rrect(float x0, float y0, float x1, float y1, float r, uint16_t c) {
  x0 *= K; y0 *= K; x1 *= K; y1 *= K; r *= K;
  float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2 - r, hy = (y1 - y0) / 2 - r;
  for (int y = (int)y0 - 1; y <= (int)y1 + 1; y++) for (int x = (int)x0 - 1; x <= (int)x1 + 1; x++) {
    float qx = fabsf(x + 0.5f - cx) - hx, qy = fabsf(y + 0.5f - cy) - hy;
    float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0);
    float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - r;
    blend(x, y, c, clamp01(0.5f - d) * gA);
  }
}

void arc_band(float r0, float r1, float deg, uint16_t c) {
  if (deg <= 0) return;
  r0 *= K; r1 *= K;
  const float cx = CX * K, cy = CY * K;
  float ro = r1 + 1, ri = r0 - 1;
  for (int y = (int)(cy - ro); y <= (int)(cy + ro); y++) {
    float dy = y + 0.5f - cy; if (fabsf(dy) > ro) continue;
    float xo = sqrtf(ro * ro - dy * dy), xi = fabsf(dy) < ri ? sqrtf(ri * ri - dy * dy) : 0;
    for (int side = -1; side <= 1; side += 2) {
      int xa = (int)floorf(side < 0 ? cx - xo : cx + xi), xb = (int)ceilf(side < 0 ? cx - xi : cx + xo);
      for (int x = xa; x <= xb; x++) {
        float dx = x + 0.5f - cx, rr = sqrtf(dx * dx + dy * dy);
        if (rr < ri || rr > ro) continue;
        float a = atan2f(dx, -dy) * 180.f / (float)M_PI; if (a < 0) a += 360;
        if (a > deg) continue;
        blend(x, y, c, clamp01(fminf(rr - r0, r1 - rr) + 0.5f));
      }
    }
  }
}

void wx_arc(float r0, float r1, float a0, float a1, uint16_t c, float alpha) {
  r0 *= K; r1 *= K;
  const float cx = CX * K, cy = CY * K;
  float ro = r1 + 1, ri = r0 - 1;
  for (int y = (int)(cy - ro); y <= (int)(cy + ro); y++) for (int x = (int)(cx - ro); x <= (int)(cx + ro); x++) {
    float dx = x + 0.5f - cx, dy = y + 0.5f - cy, rr = sqrtf(dx * dx + dy * dy);
    if (rr < ri || rr > ro) continue;
    float a = atan2f(dx, -dy) * 57.29578f; if (a < a0 || a > a1) continue;
    blend(x, y, c, alpha * clamp01(fminf(rr - r0, r1 - rr) + 0.5f) * clamp01(fminf(a - a0, a1 - a) * rr * 0.01745f + 0.5f));
  }
}

void wx_blob(float cx, float cy, float rx, float ry, uint16_t col, float alpha) {
  cx *= K; cy *= K; rx *= K; ry *= K;
  for (int y = (int)(cy - ry); y <= (int)(cy + ry); y++) { if ((unsigned)y >= (unsigned)PW) continue;
    for (int x = (int)(cx - rx); x <= (int)(cx + rx); x++) {
      float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry, d = dx * dx + dy * dy; if (d >= 1) continue;
      float k = 1 - d; blend(x, y, col, alpha * k * k);
    } }
}

void dir(float deg, float& ux, float& uy) { float a = deg * (float)M_PI / 180.f; ux = sinf(a); uy = -cosf(a); }

void darken_rows(float y0, float y1, float a0, float a1) {
  int p0 = (int)(y0 * K), p1 = (int)(y1 * K);
  if (p0 < 0) p0 = 0; if (p1 > PW) p1 = PW;
  for (int y = p0; y < p1; y++) { float t = (y - p0) / (float)(p1 - p0 > 1 ? p1 - p0 : 1), al = a0 + (a1 - a0) * t;
    for (int x = 0; x < PW; x++) blend(x, y, 0, al); }
}

// ---------------------------------------------------------------- text
int glyph_index(char ch) { if (ch >= '0' && ch <= '9') return ch - '0'; return ch == ':' ? 10 : ch == '.' ? 11 : ch == '-' ? 12 : -1; }
int ga(char c) { unsigned char ch = (unsigned char)c; return ch >= 32 && ch <= 128 ? ch - 32 : '?' - 32; }

static void glyph(const FaceFont& f, const FaceGlyph& g, int x, int y0, uint16_t c) {
  const uint8_t* a = f.a8 + g.off;
  for (int yy = 0; yy < f.h; yy++) for (int xx = 0; xx < g.w; xx++) { uint8_t v = a[yy * g.w + xx]; if (v) blend(x + xx, y0 + yy, c, v / 255.f); }
}

float numw(const FaceFont& f, const char* s) { int w = 0; for (; *s; s++) { int g = glyph_index(*s); if (g >= 0) w += f.g[g].w; } return w / K; }

void text(const FaceFont& f, const char* s, float cx, float cy, uint16_t c) {
  int w = 0; for (const char* q = s; *q; q++) { int g = glyph_index(*q); if (g >= 0) w += f.g[g].w; }
  int x = (int)lroundf(cx * K - w / 2.f), y0 = (int)lroundf(cy * K - f.h / 2.f);
  for (const char* q = s; *q; q++) { int g = glyph_index(*q); if (g < 0) continue; glyph(f, f.g[g], x, y0, c); x += f.g[g].w; }
}

static int ta_wp(const FaceFont& f, const char* s) { int w = 0; for (; *s; s++) w += f.g[ga(*s)].w; return w; }
float ta_w(const FaceFont& f, const char* s) { return ta_wp(f, s) / K; }

void ta(const FaceFont& f, const char* s0, float x, float y, uint16_t c, int align, float maxw) {
  char s[64]; cpy(s, s0, sizeof s);
  if (maxw > 0 && ta_w(f, s) > maxw) { int n = strlen(s); while (n > 1 && ta_w(f, s) + ta_w(f, "..") > maxw) s[--n] = 0; while (n && s[n - 1] == ' ') s[--n] = 0; strcat(s, ".."); }
  int w = ta_wp(f, s); float xp = x * K;
  int x0 = (int)lroundf(align < 0 ? xp : align > 0 ? xp - w : xp - w / 2.f), y0 = (int)lroundf(y * K - f.h / 2.f);
  for (const char* q = s; *q; q++) { const FaceGlyph& g = f.g[ga(*q)]; glyph(f, g, x0, y0, c); x0 += g.w; }
}

void ta_tr(const FaceFont& f, const char* s0, float cx, float cy, uint16_t c, float tr) {
  char s[64]; int n = 0; for (; s0[n] && n < 63; n++) s[n] = (s0[n] >= 'a' && s0[n] <= 'z') ? s0[n] - 32 : s0[n]; s[n] = 0;
  float trp = tr * K, w = 0; for (int i = 0; i < n; i++) w += f.g[ga(s[i])].w + (i ? trp : 0);
  float x = cx * K - w / 2.f; int y0 = (int)lroundf(cy * K - f.h / 2.f);
  for (int i = 0; i < n; i++) { const FaceGlyph& g = f.g[ga(s[i])]; glyph(f, g, (int)lroundf(x), y0, c); x += g.w + trp; }
}

float ta_tr_w(const FaceFont& f, const char* s, float tr) {
  float w = 0; for (int i = 0; s[i]; i++) w += f.g[ga(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i])].w / K + (i ? tr : 0); return w;
}

void tk(const FaceFont& f, const char* s, float cx, float cy, uint16_t c) { ta_tr(f, s, cx, cy, c, &f == &fb_sm ? 1.3f : &f == &fb_md ? 1.6f : 2.4f); }

void sprite(const FaceSprite& s, float cx, float cy, uint16_t c) {
  int x0 = (int)lroundf(cx * K - s.w / 2.f), y0 = (int)lroundf(cy * K - s.h / 2.f);
  for (int y = 0; y < s.h; y++) for (int x = 0; x < s.w; x++) { uint8_t v = s.a8[y * s.w + x]; if (v) blend(x0 + x, y0 + y, c, v / 255.f); }
}

int wrap_lines(const FaceFont& f, const char* s, float maxw, char out[][64], int maxLines) {   // greedy word wrap; "..." if it runs over
  int n = 0; char ln[64] = ""; const char* p = s;
  while (*p && n < maxLines) {
    while (*p == ' ') p++; if (!*p) break;
    const char* e = p; while (*e && *e != ' ') e++;
    char word[40]; int wl = (int)(e - p); if (wl > 39) wl = 39; memcpy(word, p, wl); word[wl] = 0;
    char trial[64]; snprintf(trial, sizeof trial, "%s%s%s", ln, ln[0] ? " " : "", word);
    if (ta_w(f, trial) <= maxw || !ln[0]) { cpy(ln, trial, sizeof ln); p = e; }
    else { cpy(out[n++], ln, 64); ln[0] = 0; }
  }
  if (ln[0] && n < maxLines) cpy(out[n++], ln, 64);
  if (*p && n > 0) { char* l = out[n - 1]; int len = strlen(l); while (len > 1 && ta_w(f, l) + ta_w(f, "...") > maxw) l[--len] = 0; strcat(l, "..."); }
  return n;
}

// ---------------------------------------------------------------- 2049 grounds
// A hazy, cinematic ground: a vertical gradient per key, a glow (or a dim sun in dust), drifting haze, a row of dark
// towers with a few lit windows, rain on the teal keys, fine scanlines and a vignette.
void tm_2049(int key) {
  static const uint8_t TOP[5][3] = {{150, 62, 10}, {10, 54, 66}, {86, 14, 62}, {10, 60, 62}, {124, 18, 16}};
  static const uint8_t BOT[5][3] = {{36, 12, 4}, {3, 16, 22}, {18, 4, 22}, {3, 18, 20}, {26, 4, 6}};
  static const uint8_t HAZE[5][3] = {{255, 150, 50}, {40, 190, 200}, {255, 70, 170}, {40, 200, 180}, {255, 80, 64}};
  if (key < 0 || key > 4) key = 0;
  const uint8_t* tp = TOP[key]; const uint8_t* bt = BOT[key]; uint16_t hz = c565(HAZE[key][0], HAZE[key][1], HAZE[key][2]);
  for (int y = 0; y < PW; y++) { float t = y / (float)(PW - 1); t = t * t * (3 - 2 * t);
    uint16_t col = c565((uint8_t)(tp[0] + (bt[0] - tp[0]) * t), (uint8_t)(tp[1] + (bt[1] - tp[1]) * t), (uint8_t)(tp[2] + (bt[2] - tp[2]) * t));
    uint16_t* row = fb + y * PW; for (int x = 0; x < PW; x++) row[x] = col; }
  uint32_t seed = 0x1234ABCDu ^ (uint32_t)(key * 2654435761u);
  auto rnd = [&]() -> int { seed = seed * 1664525u + 1013904223u; return (int)((seed >> 8) & 0xFFFF); };
  if (key == 0 || key == 4) { wx_blob(CX, 120, 150, 150, hz, 0.34f); wx_blob(CX, 120, 62, 62, c565(255, 190, 110), 0.5f); }
  else wx_blob(CX, 110, 200, 130, hz, 0.30f);
  for (int i = 0; i < 7; i++) wx_blob(rnd() % W, 150 + i * 22 + rnd() % 14, 170 + rnd() % 90, 16 + rnd() % 10, hz, 0.10f);
  for (int i = 0; i < 16; i++) { int w = 14 + rnd() % 22, x = i * 24 - 8 + rnd() % 8, h = 10 + rnd() % 30; if (i == 5 || i == 11) h += 14;
    gA = 0.80f; rrect(x, W - 26 - h, x + w, W + 4, 1.5f, 0); gA = 1.f;
    for (int k = 0; k < 4; k++) { int wx_ = x + 2 + rnd() % (w - 3), wy = W - 26 - h + 4 + rnd() % (h + 10); gA = 0.55f; rrect(wx_, wy, wx_ + 2, wy + 1.5f, 0.5f, hz); gA = 1.f; } }
  if (key >= 1 && key <= 3) { gA = 0.22f; for (int i = 0; i < 80; i++) { float x = rnd() % 380 - 10, y = rnd() % W, L = 10 + rnd() % 12; line(x, y, x - L * 0.22f, y + L, 1.1f, c565(190, 230, 235)); } gA = 1.f; }
  for (int y = 0; y < PW; y += 4) { uint16_t* row = fb + y * PW; for (int x = 0; x < PW; x++) { uint16_t p = row[x];
    row[x] = (uint16_t)((((p >> 11) & 31) * 13 / 16) << 11 | (((p >> 5) & 63) * 13 / 16) << 5 | ((p & 31) * 13 / 16)); } }
  for (int y = 0; y < PW; y++) for (int x = 0; x < PW; x++) { float dx = (x + 0.5f) / K - CX, dy = (y + 0.5f) / K - CY, r = (dx * dx + dy * dy) / (180.f * 180.f);
    if (r > 0.45f) blend(x, y, 0, clamp01((r - 0.45f) * 0.9f)); }
}

static uint16_t* grounds[6]; static int groundKey[6] = {-1, -1, -1, -1, -1, -1};
bool cached_ground(int slot, int key) {
  if (slot < 0 || slot >= 6 || !grounds[slot] || groundKey[slot] != key) return false;
  memcpy(fb, grounds[slot], PW * PW * 2); return true;
}
void save_ground(int slot, int key) {
  if (slot < 0 || slot >= 6) return;
  if (!grounds[slot]) grounds[slot] = (uint16_t*)heap_caps_malloc(PW * PW * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!grounds[slot]) return;
  memcpy(grounds[slot], fb, PW * PW * 2); groundKey[slot] = key;
}

}  // namespace heph
