// SPDX-License-Identifier: Apache-2.0
/*
 * Airspace radar screen (a port of the Charlie sphere's radar face).
 *
 * A dark street map centred on home (tools/make_radar_map.py; plain black with
 * the rings when the map header isn't there), live aircraft within ~14 nm as
 * top-down airliner icons pointing along their track, short trails, labels
 * (callsign, altitude, route), and a chip for the closest plane. Planes move
 * between updates by dead reckoning. Tap a plane for its card (airline, type,
 * route with progress, distance, altitude, speed, registration); tap again to
 * go back.
 *
 * Traffic: app_voice asks the community ADS-B feed directly every 10 s while
 * the screen shows, and the relay adds airline and route labels.
 */
#include "clock_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_voice.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "radar_font.h"

#if __has_include("radar_map.h")
#include "radar_map.h"
#define HAVE_MAP 1
#else
#define HAVE_MAP 0
#endif

static const char *TAG = "radar_face";

#define FW 480
#define CX 240.0f
#define CY 240.0f
#define PPN 25.0f              /* px per nm: the 8 nm ring at r = 200 */
#define RMAX 14
#define TRAIL 8
#define JSON_MAX (12 * 1024)
#define POLL_US (10LL * 1000 * 1000)
#define FRAME_US (500LL * 1000)

typedef struct {
    char hex[8], cs[10], rt[20], type[8], reg[10], desc[40];
    char al[28], o[5], oc[26], d[5], dc[26];
    float x, y;
    int trk, alt100, gs, vr, pct, kind;
    float tx[TRAIL], ty[TRAIL];
    int nt;
} ac_t;

static struct {
    esp_gsp_handle_t ui;
    radar_face_ids_t id;
    uint16_t current;
    uint16_t *img;
    ac_t (*a)[RMAX];           /* [2][RMAX] in PSRAM */
    int na[2], cur;            /* a[cur] is shown */
    int64_t at_us, last_req_us, frame_us;
    bool have, failed;
    char sel[8];               /* hex of the plane whose card shows, "" = radar */
    int64_t sel_gone_us;
    int32_t press_x, press_y;
    bool pressed;
    portMUX_TYPE lock;
    char *json;
    bool json_new;
} r = { .lock = portMUX_INITIALIZER_UNLOCKED };

static uint16_t *dst;
static float g_alpha = 1.0f;

/* ---- pixels ---------------------------------------------------------------- */

static inline uint16_t c565(int R, int G, int B)
{
    return (uint16_t)(((R & 0xF8) << 8) | ((G & 0xFC) << 3) | (B >> 3));
}

static inline void blend(int x, int y, uint16_t c, float a)
{
    if (x < 0 || y < 0 || x >= FW || y >= FW) {
        return;
    }
    a *= g_alpha;
    if (a <= 0.004f) {
        return;
    }
    if (a > 1) {
        a = 1;
    }
    uint16_t *p = &dst[y * FW + x];
    const int dr = (*p >> 11) & 31, dg = (*p >> 5) & 63, db = *p & 31;
    const int sr = (c >> 11) & 31, sg = (c >> 5) & 63, sb = c & 31;
    *p = (uint16_t)(((dr + (int)((sr - dr) * a)) << 11) | ((dg + (int)((sg - dg) * a)) << 5) | (db + (int)((sb - db) * a)));
}

static inline float clamp01(float v)
{
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

static void line(float x0, float y0, float x1, float y1, float w, uint16_t c)
{
    const int xa = (int)fminf(x0, x1) - (int)w - 1, xb = (int)fmaxf(x0, x1) + (int)w + 1;
    const int ya = (int)fminf(y0, y1) - (int)w - 1, yb = (int)fmaxf(y0, y1) + (int)w + 1;
    const float ex = x1 - x0, ey = y1 - y0, l2 = fmaxf(ex * ex + ey * ey, 1e-6f);
    for (int y = ya; y <= yb; ++y) {
        for (int x = xa; x <= xb; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            float t = ((px - x0) * ex + (py - y0) * ey) / l2;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            const float dx = x0 + ex * t - px, dy = y0 + ey * t - py;
            blend(x, y, c, clamp01(w / 2 + 0.5f - sqrtf(dx * dx + dy * dy)));
        }
    }
}

static void rrect(float x0, float y0, float x1, float y1, float rad, uint16_t c)
{
    for (int y = (int)y0; y <= (int)y1; ++y) {
        for (int x = (int)x0; x <= (int)x1; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            const float qx = fmaxf(fmaxf(x0 + rad - px, px - (x1 - rad)), 0);
            const float qy = fmaxf(fmaxf(y0 + rad - py, py - (y1 - rad)), 0);
            blend(x, y, c, clamp01(rad + 0.5f - sqrtf(qx * qx + qy * qy)));
        }
    }
}

typedef struct {
    float x, y;
} pt_t;

/* Anti-aliased filled polygon with a thin dark outline (signed distance). */
static void poly(const pt_t *q, int n, uint16_t body, float outline)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; ++i) {
        x0 = fminf(x0, q[i].x);
        y0 = fminf(y0, q[i].y);
        x1 = fmaxf(x1, q[i].x);
        y1 = fmaxf(y1, q[i].y);
    }
    const uint16_t ink = c565(0, 0, 0);
    for (int y = (int)y0 - 2; y <= (int)y1 + 2; ++y) {
        for (int x = (int)x0 - 2; x <= (int)x1 + 2; ++x) {
            const float fx = x + 0.5f, fy = y + 0.5f;
            float d = 1e9f;
            bool in = false;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                const pt_t A = q[i], B = q[j];
                if (((A.y > fy) != (B.y > fy)) && fx < (B.x - A.x) * (fy - A.y) / (B.y - A.y) + A.x) {
                    in = !in;
                }
                const float ex = B.x - A.x, ey = B.y - A.y;
                float t = ((fx - A.x) * ex + (fy - A.y) * ey) / fmaxf(ex * ex + ey * ey, 1e-6f);
                t = t < 0 ? 0 : (t > 1 ? 1 : t);
                const float dx = A.x + ex * t - fx, dy = A.y + ey * t - fy;
                d = fminf(d, dx * dx + dy * dy);
            }
            const float sd = in ? -sqrtf(d) : sqrtf(d);
            if (outline > 0) {
                blend(x, y, ink, clamp01(outline + 0.3f - sd));
            }
            blend(x, y, body, clamp01(0.2f - sd));
        }
    }
}

/* The home display's top-down airliner, nose north, ~20 units long. */
static const pt_t PLANE[] = { {0, -10}, {1.4f, -8}, {1.4f, -2.6f}, {9, 1.6f}, {9, 3.2f}, {1.4f, 1.2f}, {1.2f, 6.4f},
                              {3.6f, 8.2f}, {3.6f, 9.4f}, {0, 8.6f}, {-3.6f, 9.4f}, {-3.6f, 8.2f}, {-1.2f, 6.4f},
                              {-1.4f, 1.2f}, {-9, 3.2f}, {-9, 1.6f}, {-1.4f, -2.6f}, {-1.4f, -8} };
#define PLANE_N (int)(sizeof(PLANE) / sizeof(PLANE[0]))

static void plane_icon(float px, float py, float deg, float sc, uint16_t c)
{
    pt_t q[PLANE_N];
    const float a = deg * (float)M_PI / 180.0f, cs = cosf(a), sn = sinf(a);
    for (int i = 0; i < PLANE_N; ++i) {
        const float x = PLANE[i].x * sc, y = PLANE[i].y * sc;
        q[i] = (pt_t){ px + x * cs - y * sn, py + x * sn + y * cs };
    }
    poly(q, PLANE_N, c, 1.2f);
}

/* ---- text ------------------------------------------------------------------ */

static int gidx(char ch)
{
    const unsigned char u = (unsigned char)ch;
    return u >= 32 && u <= 128 ? u - 32 : '?' - 32;
}

static int text_w(const rf_font_t *f, const char *s)
{
    int w = 0;
    for (; *s; ++s) {
        w += f->g[gidx(*s)].w;
    }
    return w;
}

/* align -1 left, 0 centre, 1 right at x; vertically centred on y; maxw > 0 trims with "..". */
static void text(const rf_font_t *f, const char *s0, float x, float y, uint16_t c, int align, int maxw)
{
    char s[64];
    strlcpy(s, s0 ? s0 : "", sizeof(s));
    if (maxw > 0 && text_w(f, s) > maxw) {
        int n = (int)strlen(s);
        while (n > 1 && text_w(f, s) + text_w(f, "..") > maxw) {
            s[--n] = '\0';
        }
        while (n && s[n - 1] == ' ') {
            s[--n] = '\0';
        }
        strlcat(s, "..", sizeof(s));
    }
    const int w = text_w(f, s);
    int x0 = (int)lroundf(align < 0 ? x : (align > 0 ? x - w : x - w / 2.0f));
    const int y0 = (int)lroundf(y - f->h / 2.0f);
    for (const char *q = s; *q; ++q) {
        const rf_glyph_t *g = &f->g[gidx(*q)];
        const uint8_t *a8 = f->a8 + g->off;
        for (int yy = 0; yy < f->h; ++yy) {
            for (int xx = 0; xx < g->w; ++xx) {
                const uint8_t v = a8[yy * g->w + xx];
                if (v) {
                    blend(x0 + xx, y0 + yy, c, v / 255.0f);
                }
            }
        }
        x0 += g->w;
    }
}

static void text_halo(const rf_font_t *f, const char *s, float x, float y, uint16_t c, int align)
{
    static const int8_t o[8][2] = { {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1} };
    for (int i = 0; i < 8; ++i) {
        text(f, s, x + o[i][0] * 1.6f, y + o[i][1] * 1.6f, c565(0, 0, 0), align, 0);
    }
    text(f, s, x, y, c, align, 0);
}

/* ---- aircraft -------------------------------------------------------------- */

static void ac_pos(const ac_t *a, float *x, float *y)   /* dead reckoning since the last update (<= 20 s) */
{
    float dt = (esp_timer_get_time() - r.at_us) / 1e6f;
    dt = dt > 20 ? 20 : dt;
    *x = a->x;
    *y = a->y;
    if (a->trk >= 0 && a->gs > 0) {
        const float d = a->gs / 3600.0f * dt, rad = a->trk * (float)M_PI / 180.0f;
        *x += d * sinf(rad);
        *y += d * cosf(rad);
    }
}

static const ac_t *ac_find(const char *hex)
{
    for (int i = 0; i < r.na[r.cur]; ++i) {
        if (!strcmp(r.a[r.cur][i].hex, hex)) {
            return &r.a[r.cur][i];
        }
    }
    return NULL;
}

static void alt_short(char *b, size_t n, int alt100)   /* "3.3k ft" / "11k ft" */
{
    if (alt100 < 0) {
        b[0] = '\0';
    } else if (alt100 >= 100) {
        snprintf(b, n, "%dk ft", (alt100 + 5) / 10);
    } else {
        snprintf(b, n, "%d.%dk ft", alt100 / 10, alt100 % 10);
    }
}

static void alt_long(char *b, size_t n, int alt100)
{
    if (alt100 < 0) {
        snprintf(b, n, "--");
        return;
    }
    const int f = alt100 * 100;
    if (f >= 1000) {
        snprintf(b, n, "%d,%03d ft", f / 1000, f % 1000);
    } else {
        snprintf(b, n, "%d ft", f);
    }
}

static const char *const C8[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };

static const char *compass(float x, float y)
{
    float brg = atan2f(x, y) * 180.0f / (float)M_PI;
    if (brg < 0) {
        brg += 360;
    }
    return C8[((int)(brg + 22.5f) % 360) / 45];
}

/* ---- radar ----------------------------------------------------------------- */

static void draw_base(void)
{
#if HAVE_MAP
    for (int i = 0; i < FW * FW; ++i) {
        dst[i] = radar_map_pal[radar_map_idx[i]];
    }
#else
    memset(dst, 0, FW * FW * 2);
    const uint16_t ring = c565(0, 229, 255);
    for (int y = 0; y < FW; ++y) {
        for (int x = 0; x < FW; ++x) {
            const float d = hypotf(x + 0.5f - CX, y + 0.5f - CY);
            blend(x, y, ring, 0.6f * clamp01(1.0f - fabsf(d - 8 * PPN)));
            if (((int)(atan2f(y - CY, x - CX) * 40 / (float)M_PI) & 1) == 0) {
                blend(x, y, c565(255, 255, 255), 0.16f * clamp01(0.9f - fabsf(d - 4 * PPN)));
            }
        }
    }
    text(&rf_sm, "8 nm", CX + 8 * PPN * 0.707f + 22, CY - 8 * PPN * 0.707f - 9, c565(0, 200, 225), 0, 0);
    text(&rf_sm, "N", CX, CY - 8 * PPN - 13, c565(140, 140, 140), 0, 0);
    const pt_t house[] = { {0, -11}, {10, -2}, {7, -2}, {7, 9}, {-7, 9}, {-7, -2}, {-10, -2} };
    pt_t h[7];
    for (int i = 0; i < 7; ++i) {
        h[i] = (pt_t){ CX + house[i].x * 0.82f, CY + house[i].y * 0.82f };
    }
    poly(h, 7, c565(240, 240, 240), 0);
#endif
}

typedef struct {
    float x0, y0, x1, y1;
} box_t;

static bool on_screen(box_t b)
{
    return b.x0 >= 4 && b.y0 >= 4 && b.x1 <= FW - 4 && b.y1 <= FW - 4;
}

static void draw_radar(void)
{
    draw_base();
    const ac_t *ac = r.a[r.cur];
    const int n = r.na[r.cur];
    const uint16_t cyan = c565(0, 229, 255), white = c565(255, 255, 255), gray = c565(175, 175, 175);
    float X[RMAX], Y[RMAX];
    bool on[RMAX];
    for (int i = 0; i < n; ++i) {
        float x, y;
        ac_pos(&ac[i], &x, &y);
        X[i] = CX + x * PPN;
        Y[i] = CY - y * PPN;
        on[i] = X[i] > -10 && X[i] < FW + 10 && Y[i] > -10 && Y[i] < FW + 10;
    }
    for (int i = n - 1; i >= 0; --i) {   /* trails first, so every icon sits on top */
        if (!on[i] || !ac[i].nt) {
            continue;
        }
        g_alpha = i == 0 ? 0.7f : 0.4f;
        float lx = X[i], ly = Y[i];
        for (int k = ac[i].nt - 1; k >= 0; --k) {
            const float tx = CX + ac[i].tx[k] * PPN, ty = CY - ac[i].ty[k] * PPN;
            line(lx, ly, tx, ty, 2.4f, i == 0 ? cyan : white);
            lx = tx;
            ly = ty;
        }
        g_alpha = 1.0f;
    }
    /* Labels: closest first; each takes the first side (right, left, below, above) that stays on screen and
     * clears the icons and labels already placed. One with no clear side is left off (tap the plane), except
     * the closest plane's. Drawn farthest first, so the closest is on top. */
    box_t placed[RMAX * 2 + 2];
    int np = 0;
    placed[np++] = (box_t){ CX + 8 * PPN * 0.707f - 6, CY - 8 * PPN * 0.707f - 22, CX + 8 * PPN * 0.707f + 50, CY - 8 * PPN * 0.707f + 2 };
    placed[np++] = (box_t){ 90, 388, 390, 446 };   /* closest-plane chip */
    for (int i = 0; i < n; ++i) {
        if (on[i]) {
            placed[np++] = (box_t){ X[i] - 12, Y[i] - 12, X[i] + 12, Y[i] + 12 };
        }
    }
    struct {
        float x, y;
        int al;
        bool show;
        char l1[40];
    } lab[RMAX];
    for (int i = 0; i < n; ++i) {
        lab[i].show = false;
        if (!on[i]) {
            continue;
        }
        char alt[24];
        alt_short(alt, sizeof(alt), ac[i].alt100);
        snprintf(lab[i].l1, sizeof(lab[i].l1), *alt ? "%s " RF_DOT " %s" : "%s", ac[i].cs, alt);
        const bool two = ac[i].rt[0];
        const float tw = fmaxf(text_w(&rf_md, lab[i].l1), two ? text_w(&rf_sm, ac[i].rt) : 0), th = two ? 40 : 22;
        struct {
            float x, y;
            int al;
        } opt[4] = { { X[i] + 16, Y[i], -1 }, { X[i] - 16, Y[i], 1 }, { X[i], Y[i] + 25, 0 }, { X[i], Y[i] - 19 - (two ? 18 : 0), 0 } };
        if (ac[i].trk >= 0 && sinf(ac[i].trk * (float)M_PI / 180.0f) < -0.3f) {   /* heading left: label ahead */
            const typeof(opt[0]) t = opt[0];
            opt[0] = opt[1];
            opt[1] = t;
        }
        for (int k = 0; k < 4 && !lab[i].show; ++k) {
            const float x0 = opt[k].al < 0 ? opt[k].x : (opt[k].al > 0 ? opt[k].x - tw : opt[k].x - tw / 2);
            const box_t bx = { x0, opt[k].y - 11, x0 + tw, opt[k].y - 11 + th };
            if (!on_screen(bx)) {
                continue;
            }
            bool clash = false;
            for (int q = 0; q < np && !clash; ++q) {
                const box_t o = placed[q];
                if (o.x0 == X[i] - 12 && o.y0 == Y[i] - 12) {
                    continue;   /* its own icon */
                }
                clash = bx.x0 < o.x1 && bx.x1 > o.x0 && bx.y0 < o.y1 && bx.y1 > o.y0;
            }
            if (clash) {
                continue;
            }
            lab[i].x = opt[k].x;
            lab[i].y = opt[k].y;
            lab[i].al = opt[k].al;
            lab[i].show = true;
            if (np < RMAX * 2 + 2) {
                placed[np++] = bx;
            }
        }
        if (!lab[i].show && i == 0) {
            lab[i].x = opt[0].x;
            lab[i].y = opt[0].y;
            lab[i].al = opt[0].al;
            lab[i].show = true;
        }
    }
    for (int i = n - 1; i >= 0; --i) {
        if (!lab[i].show) {
            continue;
        }
        text_halo(&rf_md, lab[i].l1, lab[i].x, lab[i].y, i == 0 ? cyan : white, lab[i].al);
        if (ac[i].rt[0]) {
            text_halo(&rf_sm, ac[i].rt, lab[i].x, lab[i].y + 18, gray, lab[i].al);
        }
    }
    for (int i = n - 1; i >= 0; --i) {
        if (on[i]) {
            plane_icon(X[i], Y[i], ac[i].trk >= 0 ? ac[i].trk : 0, i == 0 ? 1.3f : 1.05f, i == 0 ? cyan : white);
        }
    }
    /* Closest-plane chip: "3.6 nm  N7950G / 3,300 ft . NE" */
    if (n && on[0]) {
        float x, y;
        ac_pos(&ac[0], &x, &y);
        char dn[16], l2[48], alt[24];
        snprintf(dn, sizeof(dn), "%.1f", hypotf(x, y));
        alt_long(alt, sizeof(alt), ac[0].alt100);
        snprintf(l2, sizeof(l2), "%s " RF_DOT " %s", alt, compass(x, y));
        const float wn = text_w(&rf_xl, dn) + 5 + text_w(&rf_sm, "nm");
        const float wr = fmaxf(text_w(&rf_md, ac[0].cs), text_w(&rf_sm, l2)), w = wn + 16 + wr, x0 = CX - w / 2;
        g_alpha = 0.8f;
        rrect(x0 - 16, 392, x0 + w + 16, 442, 16, c565(0, 0, 0));
        g_alpha = 1.0f;
        text(&rf_xl, dn, x0, 417, cyan, -1, 0);
        text(&rf_sm, "nm", x0 + text_w(&rf_xl, dn) + 4, 424, gray, -1, 0);
        text(&rf_md, ac[0].cs, x0 + wn + 16, 405, white, -1, 0);
        text(&rf_sm, l2, x0 + wn + 16, 428, gray, -1, 0);
    } else {
        text_halo(&rf_md, !r.have ? (r.failed ? "Aircraft feed unavailable" : "Looking for aircraft...")
                                  : "No planes nearby", CX, 418, gray, 0);
    }
}

/* ---- plane card ------------------------------------------------------------ */

static void draw_card(void)
{
    memset(dst, 0, FW * FW * 2);
    const uint16_t cyan = c565(0, 210, 235), white = c565(240, 240, 240), gray = c565(150, 150, 150), dim = c565(70, 70, 74);
    const ac_t *a = ac_find(r.sel);
    if (!a) {
        text(&rf_md, "Out of range", CX, CY, c565(255, 176, 0), 0, 0);
        return;
    }
    text(&rf_xl, a->cs, CX, 70, white, 0, 400);
    const char *line1 = a->al[0] ? a->al : (a->desc[0] ? a->desc : a->type);
    text(&rf_md, line1[0] ? line1 : (a->kind == 1 ? "General aviation" : ""), CX, 110, cyan, 0, 400);
    if (a->al[0]) {
        text(&rf_sm, a->desc[0] ? a->desc : a->type, CX, 135, gray, 0, 400);
    }
    plane_icon(CX, 185, 90, 2.6f, white);
    if (a->o[0]) {   /* route: origin -> destination with progress */
        text(&rf_lg, a->o, 100, 248, white, 0, 0);
        text(&rf_lg, a->d, 380, 248, white, 0, 0);
        text(&rf_sm, a->oc, 100, 274, gray, 0, 130);
        text(&rf_sm, a->dc, 380, 274, gray, 0, 130);
        const float x0 = 158, x1 = 322, xp = x0 + (x1 - x0) * fminf(fmaxf(a->pct, 0), 100) / 100.0f;
        line(x0, 248, x1, 248, 2.5f, dim);
        line(x0, 248, xp, 248, 3.0f, cyan);
        plane_icon(xp, 248, 90, 0.95f, cyan);
        char b[8];
        snprintf(b, sizeof(b), "%d%%", a->pct);
        text(&rf_sm, b, CX, 270, cyan, 0, 0);
    } else {
        char b[48];
        if (a->trk >= 0) {
            snprintf(b, sizeof(b), "Heading %s %d%s", C8[((a->trk + 22) % 360) / 45], a->trk,
                     a->vr < 0 ? ", descending" : (a->vr > 0 ? ", climbing" : ""));
        } else {
            snprintf(b, sizeof(b), "Heading unknown");
        }
        text(&rf_md, b, CX, 258, gray, 0, 0);
    }
    float x, y;
    ac_pos(a, &x, &y);
    char dist[32], alt[24], spd[16] = "--";
    snprintf(dist, sizeof(dist), "%.1f nm %s", hypotf(x, y), compass(x, y));
    alt_long(alt, sizeof(alt), a->alt100);
    if (a->gs >= 0) {
        snprintf(spd, sizeof(spd), "%d kt", a->gs);
    }
    text(&rf_sm, "DISTANCE", 150, 318, gray, 0, 0);
    text(&rf_sm, "ALTITUDE", 330, 318, gray, 0, 0);
    text(&rf_lg, dist, 150, 346, cyan, 0, 0);
    text(&rf_lg, alt, 330, 346, white, 0, 0);
    if (a->vr) {   /* climb / descent arrow after the altitude */
        const float ax = 330 + text_w(&rf_lg, alt) / 2.0f + 12, ay = 346, s = a->vr > 0 ? -1 : 1;
        const pt_t t[3] = { { ax - 6, ay - 4 * s }, { ax + 6, ay - 4 * s }, { ax, ay + 6 * s } };
        poly(t, 3, white, 0);
    }
    text(&rf_sm, "SPEED", 150, 388, gray, 0, 0);
    text(&rf_sm, "REGISTRATION", 330, 388, gray, 0, 0);
    text(&rf_lg, spd, 150, 416, white, 0, 0);
    text(&rf_lg, a->reg[0] ? a->reg : "--", 330, 416, white, 0, 0);
    if (r.sel_gone_us) {
        text(&rf_sm, "OUT OF RANGE", CX, 452, c565(255, 176, 0), 0, 0);
    } else {
        text(&rf_sm, "tap to go back", CX, 452, dim, 0, 0);
    }
}

static void render(void)
{
    dst = r.img;
    if (r.sel[0]) {
        draw_card();
    } else {
        draw_radar();
    }
}

/* ---- data ------------------------------------------------------------------ */

static void sstr(char *d, size_t n, const cJSON *v)
{
    strlcpy(d, cJSON_IsString(v) && v->valuestring ? v->valuestring : "", n);
    for (char *p = d; *p; ++p) {
        if ((unsigned char)*p < 32 || (unsigned char)*p > 126) {
            *p = '?';
        }
    }
}

static int inum(const cJSON *v, int dflt)
{
    return cJSON_IsNumber(v) ? v->valueint : dflt;
}

static bool parse(const char *json)
{
    cJSON *o = cJSON_Parse(json);
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(o, "p");
    if (!cJSON_IsArray(p)) {
        cJSON_Delete(o);
        return false;
    }
    const cJSON *labels = cJSON_GetObjectItemCaseSensitive(o, "r");
    const int nxt = 1 - r.cur;
    const ac_t *old = r.a[r.cur];
    const int nold = r.na[r.cur];
    int n = 0;
    const cJSON *row;
    cJSON_ArrayForEach(row, p) {
        if (n >= RMAX || !cJSON_IsArray(row)) {
            break;
        }
        ac_t *a = &r.a[nxt][n];
        memset(a, 0, sizeof(*a));
        sstr(a->hex, sizeof(a->hex), cJSON_GetArrayItem(row, 0));
        sstr(a->cs, sizeof(a->cs), cJSON_GetArrayItem(row, 1));
        a->x = inum(cJSON_GetArrayItem(row, 2), 0) / 10.0f;
        a->y = inum(cJSON_GetArrayItem(row, 3), 0) / 10.0f;
        a->trk = inum(cJSON_GetArrayItem(row, 4), -1);
        a->alt100 = inum(cJSON_GetArrayItem(row, 5), -1);
        a->gs = inum(cJSON_GetArrayItem(row, 6), -1);
        a->vr = inum(cJSON_GetArrayItem(row, 7), 0);
        sstr(a->type, sizeof(a->type), cJSON_GetArrayItem(row, 8));
        sstr(a->reg, sizeof(a->reg), cJSON_GetArrayItem(row, 9));
        sstr(a->desc, sizeof(a->desc), cJSON_GetArrayItem(row, 10));
        a->pct = -1;
        const cJSON *l = cJSON_GetObjectItemCaseSensitive(labels, a->cs);
        if (cJSON_IsObject(l)) {
            sstr(a->al, sizeof(a->al), cJSON_GetObjectItemCaseSensitive(l, "al"));
            sstr(a->o, sizeof(a->o), cJSON_GetObjectItemCaseSensitive(l, "o"));
            sstr(a->oc, sizeof(a->oc), cJSON_GetObjectItemCaseSensitive(l, "oc"));
            sstr(a->d, sizeof(a->d), cJSON_GetObjectItemCaseSensitive(l, "d"));
            sstr(a->dc, sizeof(a->dc), cJSON_GetObjectItemCaseSensitive(l, "dc"));
            a->pct = inum(cJSON_GetObjectItemCaseSensitive(l, "pct"), -1);
            a->kind = inum(cJSON_GetObjectItemCaseSensitive(l, "k"), 0);
        }
        if (a->o[0] && a->d[0]) {
            strlcpy(a->rt, a->o, sizeof(a->rt));
            strlcat(a->rt, " " RF_ARROW " ", sizeof(a->rt));
            strlcat(a->rt, a->d, sizeof(a->rt));
        }
        for (int i = 0; i < nold; ++i) {   /* keep the trail: append where it was last time */
            if (strcmp(old[i].hex, a->hex)) {
                continue;
            }
            memcpy(a->tx, old[i].tx, sizeof(a->tx));
            memcpy(a->ty, old[i].ty, sizeof(a->ty));
            a->nt = old[i].nt;
            if (!a->o[0] && old[i].o[0]) {   /* the relay labels a few new callsigns per update */
                memcpy(a->al, old[i].al, sizeof(a->al));
                memcpy(a->o, old[i].o, sizeof(a->o));
                memcpy(a->oc, old[i].oc, sizeof(a->oc));
                memcpy(a->d, old[i].d, sizeof(a->d));
                memcpy(a->dc, old[i].dc, sizeof(a->dc));
                memcpy(a->rt, old[i].rt, sizeof(a->rt));
            }
            if (hypotf(old[i].x - a->x, old[i].y - a->y) > 0.03f) {
                if (a->nt == TRAIL) {
                    memmove(a->tx, a->tx + 1, sizeof(float) * (TRAIL - 1));
                    memmove(a->ty, a->ty + 1, sizeof(float) * (TRAIL - 1));
                    a->nt--;
                }
                a->tx[a->nt] = old[i].x;
                a->ty[a->nt] = old[i].y;
                a->nt++;
            }
            break;
        }
        ++n;
    }
    cJSON_Delete(o);
    r.na[nxt] = n;
    r.cur = nxt;
    r.at_us = esp_timer_get_time();
    if (r.sel[0]) {
        if (!ac_find(r.sel)) {
            if (!r.sel_gone_us) {
                r.sel_gone_us = r.at_us;
            }
        } else {
            r.sel_gone_us = 0;
        }
    }
    return true;
}

/* Relay task: copy the JSON, parse it on the UI tick. */
static void on_air(const char *json, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&r.lock);
    if (json && strlen(json) < JSON_MAX) {
        strcpy(r.json, json);
    } else {
        r.json[0] = '\0';
    }
    r.json_new = true;
    portEXIT_CRITICAL(&r.lock);
}

static void request(int64_t now)
{
    r.last_req_us = now;
    app_voice_request_air();
}

static void tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ctx;
    if (r.current != r.id.scene) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (now - r.last_req_us > POLL_US) {
        request(now);
    }
    static char *local;
    if (!local && !(local = heap_caps_malloc(JSON_MAX, MALLOC_CAP_SPIRAM))) {
        return;
    }
    bool fresh = false;
    portENTER_CRITICAL(&r.lock);
    if (r.json_new) {
        r.json_new = false;
        fresh = true;
        strcpy(local, r.json);
    }
    portEXIT_CRITICAL(&r.lock);
    if (fresh) {
        if (local[0] && parse(local)) {
            r.have = true;
            r.failed = false;
            static int64_t last_log;
            if (now - last_log > 30LL * 1000 * 1000) {
                last_log = now;
                ESP_LOGI(TAG, "%d planes; internal free %u, largest DMA block %u", r.na[r.cur],
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
            }
        } else {
            r.failed = true;
            ESP_LOGW(TAG, "air fetch failed");
        }
    }
    if (r.sel[0] && r.sel_gone_us && now - r.sel_gone_us > 8LL * 1000 * 1000) {
        r.sel[0] = '\0';   /* it flew off: back to the radar */
    }
    if (fresh || now - r.frame_us >= FRAME_US) {
        r.frame_us = now;
        render();
        esp_gsp_canvas_invalidate(ui, r.id.canvas);
    }
}

static void draw_cb(const esp_gsp_canvas_surface_t *s, void *ctx)
{
    (void)ctx;
    if (s->pixel_format != ESP_GSP_CANVAS_PIXEL_RGB565 || !r.img) {
        return;
    }
    uint16_t *px = s->pixels;
    const int stride = (int)(s->stride_bytes / 2);
    for (int y = 0; y < s->height; ++y) {
        memcpy(px + y * stride, r.img + (s->y + y) * FW + s->x, (size_t)s->width * 2);
    }
}

bool radar_face_active(void)
{
    return r.img && r.current == r.id.scene;
}

/* Taps only (a sideways drag is the scene swipe): pick the nearest plane, or go back from its card. */
bool radar_face_input(int32_t x, int32_t y, bool pressed)
{
    if (pressed) {
        if (!r.pressed) {
            r.pressed = true;
            r.press_x = x;
            r.press_y = y;
        }
        return false;
    }
    if (!r.pressed) {
        return false;
    }
    r.pressed = false;
    if (abs(x - r.press_x) > 18 || abs(y - r.press_y) > 18) {
        return false;
    }
    if (r.sel[0]) {
        r.sel[0] = '\0';
    } else {
        float best = 40;
        int bi = -1;
        for (int i = 0; i < r.na[r.cur]; ++i) {
            float ax, ay;
            ac_pos(&r.a[r.cur][i], &ax, &ay);
            const float d = hypotf(CX + ax * PPN - x, CY - ay * PPN - y);
            if (d < best) {
                best = d;
                bi = i;
            }
        }
        if (bi < 0) {
            return false;
        }
        strlcpy(r.sel, r.a[r.cur][bi].hex, sizeof(r.sel));
        r.sel_gone_us = 0;
    }
    r.frame_us = 0;   /* redraw on the next tick */
    return false;
}

void radar_face_scene_changed(uint16_t scene_id)
{
    const bool was = r.current == r.id.scene;
    r.current = scene_id;
    if (scene_id != r.id.scene || !r.img) {
        if (was) {
            r.sel[0] = '\0';
        }
        return;
    }
    esp_gsp_canvas_set_draw_cb(r.ui, r.id.canvas, draw_cb, NULL);
    render();
    const int64_t now = esp_timer_get_time();
    if (now - r.last_req_us > 3LL * 1000 * 1000) {
        request(now);
    }
}

esp_err_t radar_face_start(esp_gsp_handle_t ui, const radar_face_ids_t *ids)
{
    r.ui = ui;
    r.id = *ids;
    r.img = heap_caps_malloc(FW * FW * 2, MALLOC_CAP_SPIRAM);
    r.json = heap_caps_calloc(1, JSON_MAX, MALLOC_CAP_SPIRAM);
    r.a = heap_caps_calloc(2, sizeof(*r.a), MALLOC_CAP_SPIRAM);
    if (!r.img || !r.json || !r.a) {
        return ESP_ERR_NO_MEM;
    }
    dst = r.img;
    draw_base();
    app_voice_set_air_handler(on_air, NULL);
    esp_gsp_timer_create(ui, 100, tick, NULL);
    ESP_LOGI(TAG, "radar screen ready (%s)", HAVE_MAP ? "street map" : "no map: run tools/make_radar_map.py");
    return ESP_OK;
}
