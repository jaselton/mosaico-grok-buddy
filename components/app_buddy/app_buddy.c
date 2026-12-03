// SPDX-License-Identifier: Apache-2.0
/*
 * Grok Bot desk buddy eyes: idle (blink + glances), listening, thinking, speaking.
 * Portable between the ESP-Mosaico device and the GSP PC simulator.
 * Eye shapes are pre-rendered Grok Bot-style frames (fan-made)
 * (see tools/render_eyes.py); this controller only moves and swaps them.
 */
#include "app_buddy.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define GSP_BUNDLE_ENABLE_RAW_IDS 1   /* clock canvas bind (scene-local) */
#include "bundle_gsp.h"
#ifndef ESP_PLATFORM
/* The PC sim_bridge packs the same scenes under symbol "bridge_bundle". */
#define GSP_BUNDLE_SCENE_BUDDY   GSP_BRIDGE_BUNDLE_SCENE_BUDDY
#define GSP_BUNDLE_SCENE_CLOCK   GSP_BRIDGE_BUNDLE_SCENE_CLOCK
#define GSP_BUNDLE_SCENE_TIMER   GSP_BRIDGE_BUNDLE_SCENE_TIMER
#define GSP_BUNDLE_SCENE_WORKOUT GSP_BRIDGE_BUNDLE_SCENE_WORKOUT
#define GSP_BUNDLE_SCENE_USAGE   GSP_BRIDGE_BUNDLE_SCENE_USAGE
#define GSP_BUNDLE_SCENE_WEATHER GSP_BRIDGE_BUNDLE_SCENE_WEATHER
#define GSP_BUNDLE_SCENE_FORECAST GSP_BRIDGE_BUNDLE_SCENE_FORECAST
#define GSP_BUNDLE_SCENE_CALENDAR GSP_BRIDGE_BUNDLE_SCENE_CALENDAR
#define GSP_BUNDLE_SCENE_RADAR GSP_BRIDGE_BUNDLE_SCENE_RADAR
#define GSP_BUNDLE_SCENE_CLAUDE GSP_BRIDGE_BUNDLE_SCENE_CLAUDE
#define GSP_BUNDLE_SCENE_GROK GSP_BRIDGE_BUNDLE_SCENE_GROK
#define GSP_BUNDLE_SCENE_WX24 GSP_BRIDGE_BUNDLE_SCENE_WX24
#define GSP_BUNDLE_SCENE_WXDAYS GSP_BRIDGE_BUNDLE_SCENE_WXDAYS
#define GSP_BUNDLE_SCENE_WXRAIN GSP_BRIDGE_BUNDLE_SCENE_WXRAIN
#define GSP_BUNDLE_SCENE_WXSUN GSP_BRIDGE_BUNDLE_SCENE_WXSUN
#define GSP_BUNDLE_SCENE_CARD GSP_BRIDGE_BUNDLE_SCENE_CARD
#define GSP_BUNDLE_SCENE_NOTES GSP_BRIDGE_BUNDLE_SCENE_NOTES
#define GSP_BUNDLE_SCENE_TITANIUM GSP_BRIDGE_BUNDLE_SCENE_TITANIUM
#define GSP_BUNDLE_SCENE_DIVE GSP_BRIDGE_BUNDLE_SCENE_DIVE
#define GSP_BUNDLE_SCENE_COCKPIT GSP_BRIDGE_BUNDLE_SCENE_COCKPIT
#define GSP_BUNDLE_SCENE_SETTINGS GSP_BRIDGE_BUNDLE_SCENE_SETTINGS
#define GSP_BUNDLE_SCENE_WIFI GSP_BRIDGE_BUNDLE_SCENE_WIFI
#define GSP_BUNDLE_SCENE_WIFIPASS GSP_BRIDGE_BUNDLE_SCENE_WIFIPASS
#endif
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#define LINE_LOCK(h) taskENTER_CRITICAL(&(h)->line_lock)
#define LINE_UNLOCK(h) taskEXIT_CRITICAL(&(h)->line_lock)
#include "esp_log.h"
#include "esp_timer.h"
static const char *TAG = "app_buddy";
#define BUDDY_LOG(...) ESP_LOGI(TAG, __VA_ARGS__)
#else
#include <stdio.h>
#define LINE_LOCK(h) ((void)(h))
#define LINE_UNLOCK(h) ((void)(h))
#define BUDDY_LOG(...) (printf(__VA_ARGS__), printf("\n"))
#endif

#define TICK_MS 33
#define FRAME_COUNT 5            /* open, think, b1, b2, b3 */
#define BAR_COUNT 9
#define DOT_COUNT 3
#define WAVE_H 140
#define BAR_MIN_H 18
#define BAR_MAX_H 132

/* Authored defaults in ui/main.json (container top-left, 160x160 frames). */
#define EYE_L_X 139
#define EYE_L_Y 118
#define EYE_R_X 267
#define EYE_R_Y 58
#define EYE_RANGE 46             /* scene bounds are +-48 */

enum { F_OPEN = 0, F_THINK, F_B1, F_B2, F_B3 };

#define DIZZY_MS   2600
#define HAPPY_MS   2200
#define STARTLE_MS 900
/* Woozy sequence (ms from start): fast spin, winding down, hard blinks,
 * shaking it off, settling back. */
#define WOOZY_FAST_END   1500
#define WOOZY_SLOW_END   3500
#define WOOZY_BLINK_END  5000
#define WOOZY_SHAKE_END  6000
#define WOOZY_MS         6500

/* Ambient sound (0..255 ~ -50..0 dBFS). */
#define AMB_SPEECH_RISE  40     /* above the room baseline: someone talking */
#define AMB_BANG_RISE    90     /* sudden jump: startle */
#define AMB_BANG_MIN     170
#define AMB_ATTENTIVE_MS 1500   /* stay perked up this long after sound */
#define AMB_DROWSY_MS    (3 * 60 * 1000)
#define AMB_BANG_COOLDOWN_MS 4000

typedef esp_gsp_err_t (*vis_fn_t)(esp_gsp_handle_t, bool);

static const vis_fn_t s_left[FRAME_COUNT] = {
    gsp_buddy_eye_l_open_set_visible, gsp_buddy_eye_l_think_set_visible,
    gsp_buddy_eye_l_b1_set_visible, gsp_buddy_eye_l_b2_set_visible,
    gsp_buddy_eye_l_b3_set_visible,
};
static const vis_fn_t s_right[FRAME_COUNT] = {
    gsp_buddy_eye_r_open_set_visible, gsp_buddy_eye_r_think_set_visible,
    gsp_buddy_eye_r_b1_set_visible, gsp_buddy_eye_r_b2_set_visible,
    gsp_buddy_eye_r_b3_set_visible,
};
typedef esp_gsp_err_t (*int_fn_t)(esp_gsp_handle_t, int32_t);

/* Generated typed setters (runtime timer callbacks run on the render task). */
static const int_fn_t s_bar_h[BAR_COUNT] = {
    gsp_buddy_bar_0_set_h, gsp_buddy_bar_1_set_h, gsp_buddy_bar_2_set_h,
    gsp_buddy_bar_3_set_h, gsp_buddy_bar_4_set_h, gsp_buddy_bar_5_set_h,
    gsp_buddy_bar_6_set_h, gsp_buddy_bar_7_set_h, gsp_buddy_bar_8_set_h,
};
static const int_fn_t s_bar_y[BAR_COUNT] = {
    gsp_buddy_bar_0_set_y, gsp_buddy_bar_1_set_y, gsp_buddy_bar_2_set_y,
    gsp_buddy_bar_3_set_y, gsp_buddy_bar_4_set_y, gsp_buddy_bar_5_set_y,
    gsp_buddy_bar_6_set_y, gsp_buddy_bar_7_set_y, gsp_buddy_bar_8_set_y,
};
static const int_fn_t s_dot_alpha[DOT_COUNT] = {
    gsp_buddy_dot_0_set_opacity, gsp_buddy_dot_1_set_opacity, gsp_buddy_dot_2_set_opacity,
};

/* Blink: close fast, open a little slower (frames per 33 ms tick). */
static const uint8_t s_blink_seq[] = { F_B1, F_B2, F_B3, F_B3, F_B2, F_B1 };
#define BLINK_LEN (sizeof(s_blink_seq) / sizeof(s_blink_seq[0]))

struct app_buddy {
    esp_gsp_handle_t ui;
    void *timer;
    app_buddy_state_t state;
    uint32_t t_ms;
    uint32_t frames, blinks, taps;
    uint32_t rng;
    /* eyes */
    int shown_frame;
    int blink_pos;               /* -1 = not blinking */
    uint32_t next_blink_ms;
    bool double_blink;
    float gx, gy;                /* current glance offset */
    float tx, ty;                /* glance target */
    uint32_t next_glance_ms;
    int last_dx, last_dy;
    int eye_l_dy, eye_r_dy;          /* per-eye offsets for tilted expressions */
    int last_l_dy, last_r_dy;
    atomic_int pending_expr;         /* app_buddy_expr_t or -1 */
    atomic_int ambient;              /* latest room level, -1 = none yet */
    float amb_base, amb_fast;
    uint32_t amb_loud_since_ms, amb_attentive_until_ms, amb_last_sound_ms, amb_bang_ok_ms;
    bool drowsy;
    int expr;
    uint32_t expr_until_ms;
    /* speaking */
    float bar_h[BAR_COUNT];
    float bar_target[BAR_COUNT];
    int bar_shown[BAR_COUNT];
    /* thinking */
    int dot_shown[DOT_COUNT];
    esp_gsp_err_t last_error;
    /* Cross-task inputs, consumed on the render task. -1 = no pending state. */
    atomic_int pending_state;
    atomic_int level;            /* 0..255 */
    atomic_bool has_level;
    atomic_bool busy;
#ifdef ESP_PLATFORM
    portMUX_TYPE line_lock;
#endif
    char status[64];
    char note[APP_BUDDY_NOTE_COUNT][64];            /* a background task is running: show slow dots when idle */
    bool dots_on;
    float level_smooth;
    app_buddy_tap_cb_t tap_cb;
    void *tap_ctx;
    app_buddy_tap_cb_t pet_cb;
    void *pet_ctx;
    app_buddy_scene_cb_t scene_cb;
    void *scene_ctx;
    app_buddy_call_cb_t call_cb;    /* callback actions from the other scenes */
    void *call_ctx;
    uint16_t scene;   /* scene currently showing */
    uint32_t ignore_tap_until_ms;    /* a long press is followed by its release click */
    /* Reactions, sleep and tilt (cross-task inputs, consumed on the render task). */
    atomic_int pending_react;        /* -1 none */
    atomic_bool asleep;
    atomic_bool alarm;
    atomic_int tilt_x, tilt_y;       /* -100..100 */
    atomic_int gaze_x, gaze_y;       /* where the camera sees someone, -100..100 */
    atomic_llong gaze_until_us;      /* gaze is live until then */
    atomic_int live_state;           /* state, for readers on other tasks */
    int react;                       /* active reaction or -1 */
    uint32_t react_start_ms, react_until_ms;
    float react_phase;               /* woozy spin angle, radians */
    bool was_asleep;
};

static void show_line(app_buddy_handle_t h);

static bool gaze_live(struct app_buddy *s)
{
    return esp_timer_get_time() < atomic_load(&s->gaze_until_us);
}


static void note(struct app_buddy *s, esp_gsp_err_t err)
{
    if (err != ESP_GSP_OK) {
        s->last_error = err;
    }
}

static uint32_t rnd(struct app_buddy *s)
{
    s->rng = s->rng * 1664525u + 1013904223u;
    return s->rng >> 8;
}

static int rnd_range(struct app_buddy *s, int lo, int hi)
{
    return lo + (int)(rnd(s) % (uint32_t)(hi - lo + 1));
}

static void show_frame(struct app_buddy *s, int frame)
{
    if (frame == s->shown_frame) {
        return;
    }
    /* Show the new frame first so the eye never disappears for a render. */
    note(s, s_left[frame](s->ui, true));
    note(s, s_right[frame](s->ui, true));
    if (s->shown_frame >= 0) {
        note(s, s_left[s->shown_frame](s->ui, false));
        note(s, s_right[s->shown_frame](s->ui, false));
    }
    s->shown_frame = frame;
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void move_eyes(struct app_buddy *s, int dx, int dy)
{
    dx = clampi(dx, -EYE_RANGE, EYE_RANGE);
    dy = clampi(dy, -EYE_RANGE, EYE_RANGE);
    if (dx == s->last_dx && dy == s->last_dy && s->eye_l_dy == s->last_l_dy && s->eye_r_dy == s->last_r_dy) {
        return;
    }
    note(s, esp_gsp_component_set_position(s->ui, GSP_BUDDY_OBJ_KEY_EYE_L, EYE_L_X + dx,
                                           EYE_L_Y + clampi(dy + s->eye_l_dy, -EYE_RANGE, EYE_RANGE)));
    note(s, esp_gsp_component_set_position(s->ui, GSP_BUDDY_OBJ_KEY_EYE_R, EYE_R_X + dx,
                                           EYE_R_Y + clampi(dy + s->eye_r_dy, -EYE_RANGE, EYE_RANGE)));
    s->last_dx = dx;
    s->last_dy = dy;
    s->last_l_dy = s->eye_l_dy;
    s->last_r_dy = s->eye_r_dy;
}

static void schedule_blink(struct app_buddy *s)
{
    s->next_blink_ms = s->t_ms + (uint32_t)rnd_range(s, 2200, 5600);
}

static void schedule_glance(struct app_buddy *s)
{
    s->next_glance_ms = s->t_ms + (uint32_t)rnd_range(s, 1400, 4200);
}

static void pick_glance(struct app_buddy *s)
{
    if (rnd(s) % 100 < 45) {
        s->tx = 0;           /* back to centre */
        s->ty = 0;
    } else {
        s->tx = (float)rnd_range(s, -30, 30);
        s->ty = (float)rnd_range(s, -16, 12);
    }
}

static void set_bar(struct app_buddy *s, int i, int h)
{
    h = clampi(h, BAR_MIN_H, BAR_MAX_H);
    if (h == s->bar_shown[i]) {
        return;
    }
    note(s, s_bar_h[i](s->ui, h));
    note(s, s_bar_y[i](s->ui, (WAVE_H - h) / 2));
    s->bar_shown[i] = h;
}

static void set_dot(struct app_buddy *s, int i, int alpha)
{
    alpha = clampi(alpha, 0, 255);
    if (alpha == s->dot_shown[i]) {
        return;
    }
    note(s, s_dot_alpha[i](s->ui, alpha));
    s->dot_shown[i] = alpha;
}

static void enter_state(struct app_buddy *s, app_buddy_state_t st)
{
    s->state = st;
    atomic_store(&s->live_state, (int)st);
    s->eye_l_dy = s->eye_r_dy = 0;   /* expressions only live in SPEAKING */
    s->expr = APP_BUDDY_EXPR_NONE;
    note(s, gsp_buddy_wave_set_visible(s->ui, st == APP_BUDDY_SPEAKING || st == APP_BUDDY_LISTENING));
    s->dots_on = st == APP_BUDDY_THINKING;
    note(s, gsp_buddy_dots_set_visible(s->ui, s->dots_on));
    if (st == APP_BUDDY_IDLE) {
        s->tx = 0;
        s->ty = 0;
        schedule_glance(s);
    }
    for (int i = 0; i < BAR_COUNT; ++i) {
        s->bar_h[i] = BAR_MIN_H;
        s->bar_target[i] = BAR_MIN_H;
    }
}

static void tick_bars(struct app_buddy *s)
{
    const float t = (float)s->t_ms;
    /* Syllable-like envelope: two slow sines plus jitter, centre bars taller. */
    float env = 0.55f + 0.30f * sinf(t / 260.0f) + 0.15f * sinf(t / 97.0f);
    if (env < 0.08f) {
        env = 0.08f;
    }
    for (int i = 0; i < BAR_COUNT; ++i) {
        if (s->frames % 3 == (uint32_t)(i % 3)) {
            const float c = (float)(i - (BAR_COUNT - 1) / 2) / ((BAR_COUNT - 1) / 2.0f);
            const float w = 1.0f - 0.55f * c * c;
            const float j = (float)(rnd(s) % 100) / 100.0f;
            s->bar_target[i] = BAR_MIN_H + (BAR_MAX_H - BAR_MIN_H) * env * w * (0.45f + 0.55f * j);
        }
        s->bar_h[i] += (s->bar_target[i] - s->bar_h[i]) * 0.45f;
        set_bar(s, i, (int)lroundf(s->bar_h[i]));
    }
}

/* Bars from a live level: a centre-weighted shape with per-bar jitter. */
static void tick_bars_level(struct app_buddy *s)
{
    const float target = (float)atomic_load(&s->level) / 255.0f;
    /* Fast attack, slower release so speech reads as syllables. */
    const float k = target > s->level_smooth ? 0.6f : 0.18f;
    s->level_smooth += (target - s->level_smooth) * k;
    for (int i = 0; i < BAR_COUNT; ++i) {
        if (s->frames % 2 == (uint32_t)(i % 2)) {
            const float c = (float)(i - (BAR_COUNT - 1) / 2) / ((BAR_COUNT - 1) / 2.0f);
            const float w = 1.0f - 0.55f * c * c;
            const float j = (float)(rnd(s) % 100) / 100.0f;
            s->bar_target[i] = BAR_MIN_H + (BAR_MAX_H - BAR_MIN_H) * s->level_smooth * w * (0.6f + 0.4f * j);
        }
        s->bar_h[i] += (s->bar_target[i] - s->bar_h[i]) * 0.5f;
        set_bar(s, i, (int)lroundf(s->bar_h[i]));
    }
}

static void tick_dots(struct app_buddy *s)
{
    const float phase = (float)(s->t_ms % 1200) / 1200.0f * 6.2831853f;
    for (int i = 0; i < DOT_COUNT; ++i) {
        float v = sinf(phase - (float)i * 0.9f);
        if (v < 0) {
            v = 0;
        }
        set_dot(s, i, 70 + (int)(185.0f * v));
    }
}

static void tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ui;
    struct app_buddy *s = ctx;
    if (s->scene != GSP_BUNDLE_SCENE_BUDDY) {
        return;   /* another screen is showing; the eyes resume on return */
    }
    s->t_ms += TICK_MS;
    s->frames++;
    const float t = (float)s->t_ms;

    const int pending = atomic_exchange(&s->pending_state, -1);
    if (pending >= 0 && pending != (int)s->state) {
        enter_state(s, (app_buddy_state_t)pending);
    }

    const int react_req = atomic_exchange(&s->pending_react, -1);
    if (react_req >= 0) {
        s->react = react_req;
        s->react_start_ms = s->t_ms;
        s->react_phase = 0;
        s->react_until_ms = s->t_ms + (react_req == APP_BUDDY_REACT_DIZZY  ? DIZZY_MS
                                       : react_req == APP_BUDDY_REACT_HAPPY ? HAPPY_MS
                                       : react_req == APP_BUDDY_REACT_WOOZY ? WOOZY_MS
                                                                            : STARTLE_MS);
    }
    if (s->react >= 0 && s->t_ms >= s->react_until_ms) {
        s->react = -1;
    }
    const bool asleep = atomic_load(&s->asleep);
    if (asleep != s->was_asleep) {
        s->was_asleep = asleep;
        if (asleep) {
            note(s, gsp_buddy_wave_set_visible(s->ui, false));
            note(s, gsp_buddy_dots_set_visible(s->ui, false));
            s->dots_on = false;
        } else {
            enter_state(s, s->state);   /* restore bars/dots for the current state */
            s->react = APP_BUDDY_REACT_STARTLE;
            s->react_start_ms = s->t_ms;
            s->react_until_ms = s->t_ms + STARTLE_MS;
        }
    }
    if (atomic_load(&s->alarm)) {
        /* Alarm: wide eyes darting with quick worried blinks (overrides sleep). */
        const uint32_t ph = s->t_ms % 700;
        show_frame(s, ph < 60 ? F_B2 : (ph < 110 ? F_B1 : F_OPEN));
        move_eyes(s, (int)lroundf(7.0f * sinf(t / 45.0f)), -12 + (int)lroundf(3.0f * sinf(t / 70.0f)));
        return;
    }
    if (asleep) {
        /* Eyes closed, drooped, slow breathing; nothing else runs. */
        show_frame(s, F_B3);
        move_eyes(s, 0, 16 + (int)lroundf(3.0f * sinf(t / 900.0f)));
        return;
    }
    if (s->react >= 0 && s->state == APP_BUDDY_IDLE) {
        const float k = (float)(s->t_ms - s->react_start_ms);
        float rdx = 0, rdy = 0;
        int rframe = F_OPEN;
        switch (s->react) {
        case APP_BUDDY_REACT_DIZZY: {
            const float r = 26.0f * (1.0f - k / DIZZY_MS);
            rdx = r * cosf(k / 90.0f);
            rdy = r * sinf(k / 90.0f);
            rframe = ((int)(k / 400.0f) % 3 == 1) ? F_B1 : F_OPEN;
            break;
        }
        case APP_BUDDY_REACT_HAPPY:
            rdy = -10.0f + 4.0f * sinf(k / 140.0f);
            rframe = F_B1;   /* happy squint */
            break;
        case APP_BUDDY_REACT_WOOZY:
            if (k < WOOZY_SLOW_END) {
                /* Spin: ~4 turns/s, then wind down to ~0.4 turns/s while the circle tightens. */
                float omega = 0.025f;   /* rad per ms */
                float r = 28.0f;
                if (k >= WOOZY_FAST_END) {
                    const float u = (k - WOOZY_FAST_END) / (float)(WOOZY_SLOW_END - WOOZY_FAST_END);
                    omega = 0.025f + (0.0025f - 0.025f) * u;
                    r = 28.0f - 14.0f * u;
                }
                s->react_phase += omega * TICK_MS;
                rdx = r * cosf(s->react_phase);
                rdy = r * sinf(s->react_phase);
                rframe = F_OPEN;
            } else if (k < WOOZY_BLINK_END) {
                /* Three hard blinks: squeezed shut 300 ms, open 200 ms, eyes drooping. */
                const uint32_t b = (uint32_t)(k - WOOZY_SLOW_END) % 500;
                rframe = b < 40 ? F_B2 : (b < 300 ? F_B3 : (b < 340 ? F_B2 : F_OPEN));
                rdy = 8.0f;
            } else if (k < WOOZY_SHAKE_END) {
                /* Shake it off: fast side-to-side that dies away. */
                const float u = (k - WOOZY_BLINK_END) / (float)(WOOZY_SHAKE_END - WOOZY_BLINK_END);
                rdx = 20.0f * (1.0f - u) * sinf((k - WOOZY_BLINK_END) / 22.0f);
                rdy = 8.0f * (1.0f - u);
                rframe = F_OPEN;
            } else {
                /* Settle: one normal blink back to the idle face. */
                rframe = (k - WOOZY_SHAKE_END) < 120 ? F_B1 : F_OPEN;
            }
            break;
        default:   /* STARTLE */
            rdy = -22.0f * expf(-k / 250.0f);
            rframe = k < 120 ? F_B2 : F_OPEN;
            break;
        }
        show_frame(s, rframe);
        s->gx = rdx;
        s->gy = rdy;
        move_eyes(s, (int)lroundf(rdx), (int)lroundf(rdy));
        return;
    }

    /* Blinks run in every state. */
    int base = (s->state == APP_BUDDY_THINKING) ? F_THINK : F_OPEN;
    int frame = base;
    if (s->blink_pos < 0 && s->t_ms >= s->next_blink_ms) {
        s->blink_pos = 0;
        s->blinks++;
        s->double_blink = (rnd(s) % 100) < 18;
    }
    if (s->blink_pos >= 0) {
        frame = s_blink_seq[s->blink_pos++];
        if (s->blink_pos >= (int)BLINK_LEN) {
            if (s->double_blink) {
                s->double_blink = false;
                s->blink_pos = 1;
            } else {
                s->blink_pos = -1;
                schedule_blink(s);
            }
        }
    }
    show_frame(s, frame);

    float dx = 0, dy = 0;
    switch (s->state) {
    case APP_BUDDY_IDLE: {
        /* Ambient sound: perk up at voices, startle at bangs, drowse when quiet. */
        const int amb = atomic_load(&s->ambient);
        if (amb >= 0) {
            s->amb_fast += ((float)amb - s->amb_fast) * 0.35f;
            if (s->amb_base == 0) {
                s->amb_base = s->amb_fast;
            }
            const float rise = s->amb_fast - s->amb_base;
            /* The baseline adapts slowly, and only while it is not loud. */
            if (rise < AMB_SPEECH_RISE) {
                s->amb_base += (s->amb_fast - s->amb_base) * 0.004f;
            }
            if (rise >= AMB_BANG_RISE && s->amb_fast >= AMB_BANG_MIN && s->t_ms >= s->amb_bang_ok_ms) {
                s->amb_bang_ok_ms = s->t_ms + AMB_BANG_COOLDOWN_MS;
                s->amb_last_sound_ms = s->t_ms;
                s->drowsy = false;
                s->react = APP_BUDDY_REACT_STARTLE;
                s->react_start_ms = s->t_ms;
                s->react_until_ms = s->t_ms + STARTLE_MS;
            } else if (rise >= AMB_SPEECH_RISE) {
                if (!s->amb_loud_since_ms) {
                    s->amb_loud_since_ms = s->t_ms;
                }
                if (s->t_ms - s->amb_loud_since_ms > 300) {
                    s->amb_attentive_until_ms = s->t_ms + AMB_ATTENTIVE_MS;
                    s->amb_last_sound_ms = s->t_ms;
                    if (s->drowsy) {
                        s->drowsy = false;
                        s->blink_pos = 0;   /* wake with a blink */
                    }
                }
            } else {
                s->amb_loud_since_ms = 0;
            }
            if (!s->amb_last_sound_ms) {
                s->amb_last_sound_ms = s->t_ms;
            }
            if (!s->drowsy && s->t_ms - s->amb_last_sound_ms > AMB_DROWSY_MS) {
                s->drowsy = true;
            }
        }
        if (s->drowsy) {
            /* Heavy lids, drooping, slow breathing; blinks still happen (rarely). */
            if (s->blink_pos < 0) {
                show_frame(s, F_THINK);
            }
            s->gx += (0.0f - s->gx) * 0.05f;
            s->gy += (10.0f - s->gy) * 0.05f;
            dx = s->gx;
            dy = s->gy + 2.0f * sinf(t / 1200.0f);
            if (s->next_blink_ms < s->t_ms + 4000) {
                s->next_blink_ms = s->t_ms + 6000 + (uint32_t)rnd_range(s, 0, 4000);
            }
            break;
        }
        if (s->t_ms < s->amb_attentive_until_ms) {
            /* Someone is talking: look at them (centre, slightly up), no wandering. */
            s->tx = 0;
            s->ty = -6;
            s->next_glance_ms = s->t_ms + 800;
        }
        /* Busy: slow, dim dots under idle eyes until the background task finishes. */
        const bool want = atomic_load(&s->busy);
        if (want != s->dots_on) {
            s->dots_on = want;
            note(s, gsp_buddy_dots_set_visible(s->ui, want));
        }
        if (want) {
            const float ph = (float)(s->t_ms % 2400) / 2400.0f * 6.2831853f;
            for (int i = 0; i < DOT_COUNT; ++i) {
                float v = sinf(ph - (float)i * 0.9f);
                set_dot(s, i, 40 + (int)(110.0f * (v < 0 ? 0 : v)));
            }
        }
        if (s->t_ms >= s->next_glance_ms) {
            pick_glance(s);
            schedule_glance(s);
        }
        if (gaze_live(s)) {
            /* Someone in view: watch them (overrides idle glances). */
            s->tx = (float)atomic_load(&s->gaze_x) * 0.40f;
            s->ty = (float)atomic_load(&s->gaze_y) * 0.30f;
            s->next_glance_ms = s->t_ms + 2500;
        }
        {
            /* A tilted head pulls the gaze downhill, overriding idle glances. */
            const int tx = atomic_load(&s->tilt_x);
            const int ty = atomic_load(&s->tilt_y);
            if (tx * tx + ty * ty > 15 * 15) {
                s->tx = (float)tx * 0.42f;
                s->ty = (float)ty * 0.42f;
                s->next_glance_ms = s->t_ms + 1500;
            }
        }
        /* Quick saccade toward the target, then hold. */
        s->gx += (s->tx - s->gx) * 0.28f;
        s->gy += (s->ty - s->gy) * 0.28f;
        dx = s->gx;
        dy = s->gy;
        break;
    }
    case APP_BUDDY_LISTENING:
        /* Look straight at the user, slightly raised, with a tiny attentive drift. */
        {
            const bool g = gaze_live(s);
            const float gx = g ? (float)atomic_load(&s->gaze_x) * 0.30f : 0.0f;
            const float gy = g ? (float)atomic_load(&s->gaze_y) * 0.20f - 6.0f : -6.0f;
            s->gx += (gx - s->gx) * 0.25f;
            s->gy += (gy - s->gy) * 0.25f;
        }
        dx = s->gx + 2.0f * sinf(t / 900.0f);
        dy = s->gy;
        tick_bars_level(s);
        break;
    case APP_BUDDY_THINKING:
        s->tx = 24.0f + 10.0f * sinf(t / 650.0f);
        s->ty = -26.0f + 5.0f * sinf(t / 1050.0f);
        s->gx += (s->tx - s->gx) * 0.12f;
        s->gy += (s->ty - s->gy) * 0.12f;
        dx = s->gx;
        dy = s->gy;
        tick_dots(s);
        break;
    case APP_BUDDY_SPEAKING:
    default:
        {
            const bool g = gaze_live(s);
            s->gx += ((g ? (float)atomic_load(&s->gaze_x) * 0.25f : 0.0f) - s->gx) * 0.2f;
            s->gy += ((g ? (float)atomic_load(&s->gaze_y) * 0.15f : 0.0f) - 10.0f - s->gy) * 0.2f;
        }
        dx = s->gx;
        dy = s->gy + 4.0f * sinf(t / 170.0f);
        {
            const int req = atomic_exchange(&s->pending_expr, -1);
            if (req >= 0) {
                s->expr = req;
                s->expr_until_ms = s->t_ms + 2500;
            }
            if (s->expr != APP_BUDDY_EXPR_NONE && s->t_ms >= s->expr_until_ms) {
                s->expr = APP_BUDDY_EXPR_NONE;
            }
            s->eye_l_dy = s->eye_r_dy = 0;
            switch (s->expr) {
            case APP_BUDDY_EXPR_HAPPY:
                show_frame(s, F_B1);
                dy -= 6;
                break;
            case APP_BUDDY_EXPR_LAUGH:
                show_frame(s, F_B2);
                dy += -6.0f + 6.0f * fabsf(sinf(t / 90.0f));
                break;
            case APP_BUDDY_EXPR_SURPRISED:
                show_frame(s, F_OPEN);
                dy -= 14;
                break;
            case APP_BUDDY_EXPR_CURIOUS:
                s->eye_l_dy = -10;   /* head tilt */
                s->eye_r_dy = 4;
                break;
            case APP_BUDDY_EXPR_SAD:
                show_frame(s, F_THINK);
                dy += 12;
                break;
            case APP_BUDDY_EXPR_SKEPTICAL:
                show_frame(s, F_THINK);
                s->eye_l_dy = 6;
                s->eye_r_dy = -6;
                break;
            case APP_BUDDY_EXPR_LOVE:
                show_frame(s, F_B1);
                dy += -4.0f + 3.0f * sinf(t / 250.0f);
                break;
            default:
                break;
            }
        }
        if (atomic_load(&s->has_level)) {
            tick_bars_level(s);
        } else {
            tick_bars(s);
        }
        break;
    }
    move_eyes(s, (int)lroundf(dx), (int)lroundf(dy));
}

static void on_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *ctx)
{
    (void)ui;
    struct app_buddy *s = ctx;
    if (event->type == ESP_GSP_EVENT_SCENE_CHANGED) {
        s->scene = event->scene_id;
        BUDDY_LOG("scene %u", event->scene_id);
        if (s->scene_cb) {
            s->scene_cb(event->scene_id, s->scene_ctx);
        }
        if (event->scene_id == GSP_BUNDLE_SCENE_BUDDY) {
            show_line(s);   /* the label is rebuilt with the scene */
        }
        return;
    }
    if (event->type == ESP_GSP_EVENT_CALL && event->scene_id != GSP_BUNDLE_SCENE_BUDDY) {
        if (s->call_cb) {
            s->call_cb(event->scene_id, event->action_id, (int32_t)event->arg, s->call_ctx);
        }
        return;
    }
    if (!gsp_buddy_event_is_tap(event)) {
        return;
    }
    BUDDY_LOG("touch: %s", event->arg == 1 ? "long press (pet)" : "tap");
    if (event->arg == 1) {   /* authored long-press call: petting */
        s->ignore_tap_until_ms = s->t_ms + 800;
        atomic_store(&s->pending_react, APP_BUDDY_REACT_HAPPY);
        if (s->pet_cb) {
            s->pet_cb(s->pet_ctx);
        }
        return;
    }
    if (s->t_ms < s->ignore_tap_until_ms) {
        return;
    }
    s->taps++;
    if (s->tap_cb) {
        s->tap_cb(s->tap_ctx);
        return;
    }
    enter_state(s, (app_buddy_state_t)((s->state + 1) % APP_BUDDY_STATE_COUNT));
}

esp_gsp_err_t app_buddy_request_state(app_buddy_handle_t handle, app_buddy_state_t state)
{
    if (!handle || state >= APP_BUDDY_STATE_COUNT) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    atomic_store(&handle->pending_state, (int)state);
    return ESP_GSP_OK;
}

void app_buddy_set_level(app_buddy_handle_t handle, uint8_t level)
{
    if (!handle) {
        return;
    }
    atomic_store(&handle->level, (int)level);
    atomic_store(&handle->has_level, true);
}

void app_buddy_set_ambient(app_buddy_handle_t handle, uint8_t level)
{
    if (handle) {
        atomic_store(&handle->ambient, (int)level);
    }
}

void app_buddy_express(app_buddy_handle_t handle, app_buddy_expr_t expr)
{
    if (handle) {
        atomic_store(&handle->pending_expr, (int)expr);
    }
}

void app_buddy_react(app_buddy_handle_t handle, app_buddy_reaction_t reaction)
{
    if (handle) {
        atomic_store(&handle->pending_react, (int)reaction);
    }
}

void app_buddy_set_alarm(app_buddy_handle_t handle, bool ringing)
{
    if (handle) {
        atomic_store(&handle->alarm, ringing);
    }
}

void app_buddy_set_sleep(app_buddy_handle_t handle, bool asleep)
{
    if (handle) {
        atomic_store(&handle->asleep, asleep);
    }
}

static int clamp100(int v)
{
    return v < -100 ? -100 : (v > 100 ? 100 : v);
}

void app_buddy_set_gaze(app_buddy_handle_t handle, int x, int y, int hold_ms)
{
    if (handle) {
        atomic_store(&handle->gaze_x, clamp100(x));
        atomic_store(&handle->gaze_y, clamp100(y));
        atomic_store(&handle->gaze_until_us, esp_timer_get_time() + (int64_t)hold_ms * 1000);
    }
}

app_buddy_state_t app_buddy_live_state(app_buddy_handle_t handle)
{
    return handle ? (app_buddy_state_t)atomic_load(&handle->live_state) : APP_BUDDY_IDLE;
}

uint8_t app_buddy_live_level(app_buddy_handle_t handle)
{
    return handle ? (uint8_t)atomic_load(&handle->level) : 0;
}

void app_buddy_set_tilt(app_buddy_handle_t handle, int x, int y)
{
    if (handle) {
        atomic_store(&handle->tilt_x, clamp100(x));
        atomic_store(&handle->tilt_y, clamp100(y));
    }
}

void app_buddy_set_pet_handler(app_buddy_handle_t handle, app_buddy_tap_cb_t cb, void *ctx)
{
    if (handle) {
        handle->pet_ctx = ctx;
        handle->pet_cb = cb;
    }
}

void app_buddy_set_call_handler(app_buddy_handle_t handle, app_buddy_call_cb_t cb, void *ctx)
{
    if (handle) {
        handle->call_ctx = ctx;
        handle->call_cb = cb;
    }
}

void app_buddy_set_scene_handler(app_buddy_handle_t handle, app_buddy_scene_cb_t cb, void *ctx)
{
    if (handle) {
        handle->scene_ctx = ctx;
        handle->scene_cb = cb;
    }
}

void app_buddy_screen_ids(app_buddy_screen_ids_t *out)
{
    out->clock_scene = GSP_BUNDLE_SCENE_CLOCK;
    out->clock_canvas = GSP_CLOCK_BIND_FACE;
    out->timer_scene = GSP_BUNDLE_SCENE_TIMER;
    out->timer_canvas = GSP_TIMER_BIND_TFACE;
    out->timer_digits = GSP_TIMER_BIND_TDIGITS;
    out->timer_sub = GSP_TIMER_BIND_TSUB;
    out->timer_reset = GSP_TIMER_BIND_TRESET;
    out->usage_scene = GSP_BUNDLE_SCENE_USAGE;
    out->usage_canvas = GSP_USAGE_BIND_UFACE;
    out->usage_title = GSP_USAGE_BIND_UTITLE;
    out->usage_money = GSP_USAGE_BIND_UMONEY;
    out->usage_msub = GSP_USAGE_BIND_UMSUB;
    out->usage_week = GSP_USAGE_BIND_UWEEK;
    out->usage_voice = GSP_USAGE_BIND_UVOICE;
    out->usage_upd = GSP_USAGE_BIND_UUPD;
    out->buddy_scene = GSP_BUNDLE_SCENE_BUDDY;
    out->weather_scene = GSP_BUNDLE_SCENE_WEATHER;
    out->weather_canvas = GSP_WEATHER_BIND_XFACE;
    out->weather_temp = GSP_WEATHER_BIND_XTEMP;
    out->weather_cond = GSP_WEATHER_BIND_XCOND;
    const uint16_t xh[5] = { GSP_WEATHER_BIND_XH0, GSP_WEATHER_BIND_XH1, GSP_WEATHER_BIND_XH2,
                             GSP_WEATHER_BIND_XH3, GSP_WEATHER_BIND_XH4 };
    const uint16_t xt[5] = { GSP_WEATHER_BIND_XT0, GSP_WEATHER_BIND_XT1, GSP_WEATHER_BIND_XT2,
                             GSP_WEATHER_BIND_XT3, GSP_WEATHER_BIND_XT4 };
    for (int i = 0; i < 5; ++i) {
        out->weather_hour[i] = xh[i];
        out->weather_htemp[i] = xt[i];
    }
    out->weather_upd = GSP_WEATHER_BIND_XUPD;
    out->weather_pollen = GSP_WEATHER_BIND_XPOLLEN;
    out->forecast_scene = GSP_BUNDLE_SCENE_FORECAST;
    out->forecast_canvas = GSP_FORECAST_BIND_FFACE;
    out->forecast_title = GSP_FORECAST_BIND_FTITLE;
    out->forecast_upd = GSP_FORECAST_BIND_FUPD;
    const uint16_t fd[5] = { GSP_FORECAST_BIND_FD0, GSP_FORECAST_BIND_FD1, GSP_FORECAST_BIND_FD2, GSP_FORECAST_BIND_FD3, GSP_FORECAST_BIND_FD4 };
    const uint16_t fp[5] = { GSP_FORECAST_BIND_FP0, GSP_FORECAST_BIND_FP1, GSP_FORECAST_BIND_FP2, GSP_FORECAST_BIND_FP3, GSP_FORECAST_BIND_FP4 };
    const uint16_t fl[5] = { GSP_FORECAST_BIND_FL0, GSP_FORECAST_BIND_FL1, GSP_FORECAST_BIND_FL2, GSP_FORECAST_BIND_FL3, GSP_FORECAST_BIND_FL4 };
    const uint16_t fh[5] = { GSP_FORECAST_BIND_FH0, GSP_FORECAST_BIND_FH1, GSP_FORECAST_BIND_FH2, GSP_FORECAST_BIND_FH3, GSP_FORECAST_BIND_FH4 };
    memcpy(out->forecast_day, fd, sizeof(fd));
    memcpy(out->forecast_pop, fp, sizeof(fp));
    memcpy(out->forecast_lo, fl, sizeof(fl));
    memcpy(out->forecast_hi, fh, sizeof(fh));
    out->workout_scene = GSP_BUNDLE_SCENE_WORKOUT;
    out->workout_canvas = GSP_WORKOUT_BIND_WFACE;
    out->workout_title = GSP_WORKOUT_BIND_WTITLE;
    out->workout_phase = GSP_WORKOUT_BIND_WPHASE;
    out->workout_digits = GSP_WORKOUT_BIND_WDIGITS;
    out->workout_round = GSP_WORKOUT_BIND_WROUND;
    out->workout_btn = GSP_WORKOUT_BIND_WBTN;
    out->settings_scene = GSP_BUNDLE_SCENE_SETTINGS;
    out->settings_wifi = GSP_SETTINGS_BIND_SWIFI;
    out->settings_disp = GSP_SETTINGS_BIND_SDISP;
    out->settings_snd = GSP_SETTINGS_BIND_SSND;
    out->settings_act_done = GSP_SETTINGS_ACT_ID_SDONE;
    out->settings_act_wifi = GSP_SETTINGS_ACT_ID_SWIFIB;
    out->settings_act_disp = GSP_SETTINGS_ACT_ID_SDISPB;
    out->settings_act_snd = GSP_SETTINGS_ACT_ID_SSNDB;
    out->settings_act_about = GSP_SETTINGS_ACT_ID_SABTB;
    out->disp_scene = GSP_BUNDLE_SCENE_SDISPLAY;
    out->disp_act_back = GSP_SDISPLAY_ACT_ID_DBACK;
    out->disp_act_br = GSP_SDISPLAY_ACT_ID_SBR;
    out->disp_act_dim = GSP_SDISPLAY_ACT_ID_SDIM;
    out->disp_act_hap = GSP_SDISPLAY_ACT_ID_SHAP;
    out->disp_key_dim = GSP_SDISPLAY_OBJ_KEY_SDIM;
    out->disp_key_hap = GSP_SDISPLAY_OBJ_KEY_SHAP;
    out->disp_key_mot = GSP_SDISPLAY_OBJ_KEY_SMOT;
    out->disp_act_mot = GSP_SDISPLAY_ACT_ID_SMOT;
    out->disp_mot_sub = GSP_SDISPLAY_BIND_SMOTS;
    const uint16_t dbg[6] = { GSP_SDISPLAY_BIND_SBC0, GSP_SDISPLAY_BIND_SBC1, GSP_SDISPLAY_BIND_SBC2,
                              GSP_SDISPLAY_BIND_SBC3, GSP_SDISPLAY_BIND_SBC4, GSP_SDISPLAY_BIND_SBC5 };
    const uint16_t dfg[6] = { GSP_SDISPLAY_BIND_SBT0, GSP_SDISPLAY_BIND_SBT1, GSP_SDISPLAY_BIND_SBT2,
                              GSP_SDISPLAY_BIND_SBT3, GSP_SDISPLAY_BIND_SBT4, GSP_SDISPLAY_BIND_SBT5 };
    memcpy(out->disp_seg_bg, dbg, sizeof(dbg));
    memcpy(out->disp_seg_fg, dfg, sizeof(dfg));
    out->snd_scene = GSP_BUNDLE_SCENE_SSOUND;
    out->snd_act_back = GSP_SSOUND_ACT_ID_VBACK;
    out->snd_act_vol = GSP_SSOUND_ACT_ID_SVOL;
    out->snd_act_wake = GSP_SSOUND_ACT_ID_SWAKE;
    out->snd_key_wake = GSP_SSOUND_OBJ_KEY_SWAKE;
    out->toggle_track_prop = GSP_SDISPLAY_PROP_KEY_TRACK_COLOR;
    const uint16_t vbg[5] = { GSP_SSOUND_BIND_SVC0, GSP_SSOUND_BIND_SVC1, GSP_SSOUND_BIND_SVC2,
                              GSP_SSOUND_BIND_SVC3, GSP_SSOUND_BIND_SVC4 };
    const uint16_t vfg[5] = { GSP_SSOUND_BIND_SVT0, GSP_SSOUND_BIND_SVT1, GSP_SSOUND_BIND_SVT2,
                              GSP_SSOUND_BIND_SVT3, GSP_SSOUND_BIND_SVT4 };
    memcpy(out->snd_seg_bg, vbg, sizeof(vbg));
    memcpy(out->snd_seg_fg, vfg, sizeof(vfg));
    out->about_scene = GSP_BUNDLE_SCENE_SABOUT;
    out->about_act_back = GSP_SABOUT_ACT_ID_ABACK;
    out->about_ver = GSP_SABOUT_BIND_SVER;
    out->about_net = GSP_SABOUT_BIND_SNET;
    out->about_bat = GSP_SABOUT_BIND_SBAT;
    out->about_up = GSP_SABOUT_BIND_SUP;
    out->wifi_scene = GSP_BUNDLE_SCENE_WIFI;
    out->wifi_stat = GSP_WIFI_BIND_WSTAT;
    const uint16_t wn[6] = { GSP_WIFI_BIND_WN0, GSP_WIFI_BIND_WN1, GSP_WIFI_BIND_WN2,
                             GSP_WIFI_BIND_WN3, GSP_WIFI_BIND_WN4, GSP_WIFI_BIND_WN5 };
    const uint16_t ws[6] = { GSP_WIFI_BIND_WS0, GSP_WIFI_BIND_WS1, GSP_WIFI_BIND_WS2,
                             GSP_WIFI_BIND_WS3, GSP_WIFI_BIND_WS4, GSP_WIFI_BIND_WS5 };
    memcpy(out->wifi_name, wn, sizeof(wn));
    memcpy(out->wifi_sig, ws, sizeof(ws));
    const uint16_t wv[6] = { GSP_WIFI_BIND_WV0, GSP_WIFI_BIND_WV1, GSP_WIFI_BIND_WV2,
                             GSP_WIFI_BIND_WV3, GSP_WIFI_BIND_WV4, GSP_WIFI_BIND_WV5 };
    memcpy(out->wifi_vis, wv, sizeof(wv));
    out->wifi_cur_vis = GSP_WIFI_BIND_WCV;
    out->wifi_cur_name = GSP_WIFI_BIND_WCN;
    out->wifi_cur_ip = GSP_WIFI_BIND_WCIP;
    out->wifi_forget_txt = GSP_WIFI_BIND_WFGT;
    out->wifi_act_forget = GSP_WIFI_ACT_ID_WFORGET;
    out->wifi_act_phone = GSP_WIFI_ACT_ID_WPHONE;
    out->ble_scene = GSP_BUNDLE_SCENE_SBLE;
    out->ble_name = GSP_SBLE_BIND_BNAME;
    out->ble_code = GSP_SBLE_BIND_BCODE;
    out->ble_stat = GSP_SBLE_BIND_BSTAT;
    out->ble_act_back = GSP_SBLE_ACT_ID_BBACK;
    out->wifi_act_back = GSP_WIFI_ACT_ID_WBACK;
    out->wifi_act_row = GSP_WIFI_ACT_ID_WROW;
    out->wifi_act_scan = GSP_WIFI_ACT_ID_WSCAN;
    out->pass_scene = GSP_BUNDLE_SCENE_WIFIPASS;
    out->pass_name = GSP_WIFIPASS_BIND_PNAME;
    out->pass_text = GSP_WIFIPASS_BIND_PPASS;
    out->pass_act_cancel = GSP_WIFIPASS_ACT_ID_PCANCEL;
    out->pass_act_key = GSP_WIFIPASS_ACT_ID_PKB_KEY;
    out->radar_scene = GSP_BUNDLE_SCENE_RADAR;
    out->radar_canvas = GSP_RADAR_BIND_RFACE;
    out->claude_scene = GSP_BUNDLE_SCENE_CLAUDE;
    out->claude_canvas = GSP_CLAUDE_BIND_CFACE;
    out->grok_scene = GSP_BUNDLE_SCENE_GROK;
    out->grok_canvas = GSP_GROK_BIND_GFACE;
    out->wx24_scene = GSP_BUNDLE_SCENE_WX24;
    out->wx24_canvas = GSP_WX24_BIND_HFACE;
    out->wxdays_scene = GSP_BUNDLE_SCENE_WXDAYS;
    out->wxdays_canvas = GSP_WXDAYS_BIND_DFACE;
    out->wxrain_scene = GSP_BUNDLE_SCENE_WXRAIN;
    out->wxrain_canvas = GSP_WXRAIN_BIND_NFACE;
    out->wxsun_scene = GSP_BUNDLE_SCENE_WXSUN;
    out->wxsun_canvas = GSP_WXSUN_BIND_SFACE;
    out->card_scene = GSP_BUNDLE_SCENE_CARD;
    out->card_canvas = GSP_CARD_BIND_KFACE;
    out->notes_scene = GSP_BUNDLE_SCENE_NOTES;
    out->notes_canvas = GSP_NOTES_BIND_LFACE;
    out->titanium_scene = GSP_BUNDLE_SCENE_TITANIUM;
    out->titanium_canvas = GSP_TITANIUM_BIND_TFACE;
    out->dive_scene = GSP_BUNDLE_SCENE_DIVE;
    out->dive_canvas = GSP_DIVE_BIND_VFACE;
    out->cockpit_scene = GSP_BUNDLE_SCENE_COCKPIT;
    out->cockpit_canvas = GSP_COCKPIT_BIND_OFACE;
    out->cal_scene = GSP_BUNDLE_SCENE_CALENDAR;
    out->cal_canvas = GSP_CALENDAR_BIND_KFACE;
    out->cal_date = GSP_CALENDAR_BIND_KDATE;
    out->cal_allday = GSP_CALENDAR_BIND_KALLDAY;
    out->cal_when = GSP_CALENDAR_BIND_KWHEN;
    out->cal_title = GSP_CALENDAR_BIND_KTITLE;
    out->cal_sub = GSP_CALENDAR_BIND_KSUB;
    out->cal_upd = GSP_CALENDAR_BIND_KUPD;
    const uint16_t kt[4] = { GSP_CALENDAR_BIND_KT0, GSP_CALENDAR_BIND_KT1, GSP_CALENDAR_BIND_KT2, GSP_CALENDAR_BIND_KT3 };
    const uint16_t kn[4] = { GSP_CALENDAR_BIND_KN0, GSP_CALENDAR_BIND_KN1, GSP_CALENDAR_BIND_KN2, GSP_CALENDAR_BIND_KN3 };
    memcpy(out->cal_rt, kt, sizeof(kt));
    memcpy(out->cal_rn, kn, sizeof(kn));
}

static void show_line(app_buddy_handle_t h)
{
    char line[64];
    LINE_LOCK(h);
    const char *t = h->status;
    for (int i = 0; !t[0] && i < APP_BUDDY_NOTE_COUNT; ++i) {
        t = h->note[i];
    }
    snprintf(line, sizeof(line), "%s", t);
    LINE_UNLOCK(h);
    esp_gsp_set_text(h->ui, GSP_BUDDY_BIND_VSTATUS, line);
}

void app_buddy_set_status(app_buddy_handle_t handle, const char *text)
{
    if (handle && handle->ui) {
        LINE_LOCK(handle);
        snprintf(handle->status, sizeof(handle->status), "%s", text ? text : "");
        LINE_UNLOCK(handle);
        show_line(handle);
    }
}

void app_buddy_set_note(app_buddy_handle_t handle, app_buddy_note_t slot, const char *text)
{
    if (handle && handle->ui && slot < APP_BUDDY_NOTE_COUNT) {
        LINE_LOCK(handle);
        snprintf(handle->note[slot], sizeof(handle->note[slot]), "%s", text ? text : "");
        LINE_UNLOCK(handle);
        show_line(handle);
    }
}

void app_buddy_set_busy(app_buddy_handle_t handle, bool busy)
{
    if (handle) {
        atomic_store(&handle->busy, busy);
    }
}

void app_buddy_set_tap_handler(app_buddy_handle_t handle, app_buddy_tap_cb_t cb, void *ctx)
{
    if (!handle) {
        return;
    }
    handle->tap_ctx = ctx;
    handle->tap_cb = cb;
}

esp_gsp_err_t app_buddy_set_state(app_buddy_handle_t handle, app_buddy_state_t state)
{
    if (!handle || state >= APP_BUDDY_STATE_COUNT) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    enter_state(handle, state);
    return ESP_GSP_OK;
}

esp_gsp_err_t app_buddy_create(esp_gsp_handle_t ui, app_buddy_handle_t *out_handle)
{
    if (!out_handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    if (!ui) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_buddy *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_GSP_ERR_NO_MEM;
    }
    s->ui = ui;
#ifdef ESP_PLATFORM
    s->line_lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
#endif
    s->rng = 0x6b6f7275u;
    s->shown_frame = F_OPEN;     /* scene starts with the open frames visible */
    s->blink_pos = -1;
    atomic_init(&s->pending_state, -1);
    atomic_init(&s->level, 0);
    atomic_init(&s->has_level, false);
    atomic_init(&s->busy, false);
    atomic_init(&s->pending_react, -1);
    atomic_init(&s->pending_expr, -1);
    atomic_init(&s->ambient, -1);
    atomic_init(&s->asleep, false);
    atomic_init(&s->alarm, false);
    atomic_init(&s->tilt_x, 0);
    atomic_init(&s->tilt_y, 0);
    atomic_init(&s->gaze_x, 0);
    atomic_init(&s->gaze_y, 0);
    atomic_init(&s->gaze_until_us, 0);
    atomic_init(&s->live_state, 0);
    s->react = -1;
    s->last_dx = 0;
    s->last_dy = 0;
    for (int i = 0; i < BAR_COUNT; ++i) {
        s->bar_shown[i] = -1;
    }
    for (int i = 0; i < DOT_COUNT; ++i) {
        s->dot_shown[i] = -1;
    }
    note(s, esp_gsp_set_press_feedback_enabled(ui, false));
    enter_state(s, APP_BUDDY_IDLE);
    s->next_blink_ms = 1200;
    esp_gsp_err_t err = s->last_error;
    if (err == ESP_GSP_OK) {
        err = esp_gsp_on_event(ui, on_event, s);
    }
    if (err == ESP_GSP_OK) {
        s->timer = esp_gsp_timer_create(ui, TICK_MS, tick, s);
        if (!s->timer) {
            (void)esp_gsp_on_event(ui, NULL, NULL);
            err = ESP_GSP_ERR_NO_MEM;
        }
    }
    if (err != ESP_GSP_OK) {
        free(s);
        return err;
    }
    *out_handle = s;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_buddy_read(app_buddy_handle_t handle, app_buddy_snapshot_t *out)
{
    if (!handle || !out) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out = (app_buddy_snapshot_t) {
        .state = handle->state, .frames = handle->frames, .blinks = handle->blinks,
        .taps = handle->taps, .last_error = handle->last_error,
    };
    return ESP_GSP_OK;
}

esp_gsp_err_t app_buddy_destroy(app_buddy_handle_t *handle)
{
    if (!handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_buddy *s = *handle;
    if (!s) {
        return ESP_GSP_OK;
    }
    esp_gsp_err_t err = esp_gsp_on_event(s->ui, NULL, NULL);
    if (err != ESP_GSP_OK) {
        return err;
    }
    if (s->timer) {
        err = esp_gsp_timer_delete(s->ui, s->timer);
        if (err != ESP_GSP_OK) {
            return err;
        }
        s->timer = NULL;
    }
    free(s);
    *handle = NULL;
    return ESP_GSP_OK;
}
