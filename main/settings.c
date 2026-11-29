// SPDX-License-Identifier: Apache-2.0
/*
 * Pull-down settings in the Vibe Mode style: drag down from the top edge of any
 * screen for a Settings list (Wi-Fi, Display & Haptics, Sound & Voice, About),
 * each page its own scene. Values live in NVS ("prefs") and apply at boot. The
 * back button, a swipe up from the bottom edge, or the AI button returns to the
 * screen you came from. Control presses tick the motor when haptics are on.
 */
#include "settings.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_ble.h"
#include "app_clock.h"
#include "app_motion.h"
#include "app_sense.h"
#include "app_voice.h"
#include "bsp/battery.h"
#include "bsp/display.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "settings";

#define EDGE_PX 44         /* touches starting this close to the top (or bottom) edge */
#define PULL_PX 70         /* how far to pull before it opens */
#define SAVE_DELAY_US (1500LL * 1000)

static struct {
    esp_gsp_handle_t ui;
    app_buddy_screen_ids_t id;
    settings_prefs_t p;
    uint16_t current, back_to, bounce_to;
    bool nav;                         /* the next Wi-Fi/password scene change is ours */
    atomic_int want_bounce;
    /* gesture (render task) */
    bool down, tracking, fired, from_bottom;
    int32_t x0, y0;
    /* render task -> UI tick */
    atomic_int want_open, want_close, vol, br, wake, dim, hap, mot, want_page;
    int64_t last_touch_us;            /* any touch counts as someone being here */
    int shown_br;                     /* brightness last sent to the panel, -1 unknown */
    bool idle;                        /* dimmed by Motion Wake */
    int64_t save_at_us, beep_at_us;   /* one preview beep after the volume slider settles */
    bool br_pending;                  /* apply saved brightness on the UI task */
    bool opening;                     /* settings reached by the pull-down, not a sideways swipe */
    /* Wi-Fi page */
    app_voice_wifi_ap_t aps[APP_VOICE_WIFI_SCAN_MAX], scan_in[APP_VOICE_WIFI_SCAN_MAX];
    int n_aps, n_in, sel;
    bool scanning;
    portMUX_TYPE scan_lock;
    atomic_int scan_new, want_wifi, want_back, want_scan, row, want_cancel, kb_ok, entered, forget, want_phone, want_ble_back;
    int64_t forget_armed_us, note_until_us;   /* Forget asks once; status notes show briefly */
} st = { .scan_lock = portMUX_INITIALIZER_UNLOCKED, .p = { .volume = 80, .brightness = 100, .wake_word = true, .night_dim = true, .haptics = true } };

static const int SEG_VALUES[5] = { 20, 40, 60, 80, 100 };
static const int BR_VALUES[6] = { 0, 20, 40, 60, 80, 100 };   /* 0 = Auto */

#define IDLE_AFTER_US (3LL * 60 * 1000 * 1000)   /* Motion Wake: dim after 3 quiet minutes */
#define IDLE_BRIGHTNESS 5
static int snap(int v);

/* The settings list and its pages: none of these sit in the swipe order. */
static bool is_page(uint16_t scene)
{
    return scene == st.id.settings_scene || scene == st.id.disp_scene || scene == st.id.snd_scene ||
           scene == st.id.about_scene;
}

static bool is_util(uint16_t scene)
{
    return is_page(scene) || scene == st.id.wifi_scene || scene == st.id.pass_scene || scene == st.id.ble_scene;
}

/* Settings scenes are RGB565. */
static uint32_t c565(uint32_t rgb)
{
    return ((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F);
}

static void load(void)
{
    nvs_handle_t h;
    if (nvs_open("prefs", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v;
    if (nvs_get_u8(h, "vol", &v) == ESP_OK && v <= 100) st.p.volume = v;
    if (nvs_get_u8(h, "bright", &v) == ESP_OK && v >= 10 && v <= 100) st.p.brightness = v;
    if (nvs_get_u8(h, "wake", &v) == ESP_OK) st.p.wake_word = v != 0;
    if (nvs_get_u8(h, "dim", &v) == ESP_OK) st.p.night_dim = v != 0;
    if (nvs_get_u8(h, "hap", &v) == ESP_OK) st.p.haptics = v != 0;
    if (nvs_get_u8(h, "abr", &v) == ESP_OK) st.p.auto_bright = v != 0;
    if (nvs_get_u8(h, "mot", &v) == ESP_OK) st.p.motion_wake = v != 0;
    nvs_close(h);
}

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("prefs", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, "vol", (uint8_t)st.p.volume);
    nvs_set_u8(h, "bright", (uint8_t)st.p.brightness);
    nvs_set_u8(h, "wake", st.p.wake_word);
    nvs_set_u8(h, "dim", st.p.night_dim);
    nvs_set_u8(h, "hap", st.p.haptics);
    nvs_set_u8(h, "abr", st.p.auto_bright);
    nvs_set_u8(h, "mot", st.p.motion_wake);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "saved: vol %d bright %d wake %d dim %d haptics %d", st.p.volume, st.p.brightness,
             st.p.wake_word, st.p.night_dim, st.p.haptics);
}

const settings_prefs_t *settings_prefs(void)
{
    return &st.p;
}

/* ---- pull-down gesture (render task) -------------------------------------- */

static bool intercept(esp_gsp_handle_t gsp, int32_t x, int32_t y, bool pressed, void *ctx)
{
    (void)gsp;
    (void)ctx;
    const bool on_page = is_page(st.current);
    if (pressed && !st.down) {                       /* touch began */
        st.last_touch_us = esp_timer_get_time();
        st.down = true;
        st.fired = false;
        st.from_bottom = on_page && y > 480 - 26;    /* below the last row */
        st.tracking = (!is_util(st.current) && y < EDGE_PX) || st.from_bottom;
        st.x0 = x;
        st.y0 = y;
        if (st.tracking && !st.from_bottom && app_clock_input(x, y, pressed)) {
            st.tracking = false;                     /* the timer ring's knob sits at the top edge */
            return true;
        }
    } else if (!pressed) {
        st.down = false;
    }
    if (!st.tracking) {
        return app_clock_input(x, y, pressed);       /* the one interceptor slot: chain to the clock */
    }
    /* Movement samples do arrive (probed 11/28); the release still decides as a fallback. */
    if (!st.fired) {
        const int32_t dy = st.from_bottom ? st.y0 - y : y - st.y0, dx = abs(x - st.x0);
        if (dy > PULL_PX && dx < dy) {
            st.fired = true;
            atomic_store(st.from_bottom ? &st.want_close : &st.want_open, 1);
        }
    }
    if (!pressed) {
        st.tracking = false;
    }
    return true;                                     /* the edge band belongs to the gesture */
}

/* ---- controls (render task: just record) ----------------------------------- */

static void wifi_on_call(uint16_t scene_id, uint16_t action, int32_t value);

void settings_on_call(uint16_t scene_id, uint16_t action, int32_t value)
{
    if (st.p.haptics) {
        app_motion_tick();                           /* every control press, on any screen */
    }
    if (scene_id == st.id.wifi_scene || scene_id == st.id.pass_scene) {
        wifi_on_call(scene_id, action, value);
        return;
    }
    if (scene_id == st.id.ble_scene) {
        if (action == st.id.ble_act_back) atomic_store(&st.want_ble_back, 1);
        return;
    }
    if (scene_id == st.id.settings_scene) {
        if (action == st.id.settings_act_done) atomic_store(&st.want_close, 1);
        else if (action == st.id.settings_act_wifi) atomic_store(&st.want_wifi, 1);
        else if (action == st.id.settings_act_disp) atomic_store(&st.want_page, st.id.disp_scene + 1);
        else if (action == st.id.settings_act_snd) atomic_store(&st.want_page, st.id.snd_scene + 1);
        else if (action == st.id.settings_act_about) atomic_store(&st.want_page, st.id.about_scene + 1);
    } else if (scene_id == st.id.disp_scene) {
        if (action == st.id.disp_act_back) atomic_store(&st.want_page, st.id.settings_scene + 1);
        else if (action == st.id.disp_act_br) atomic_store(&st.br, value + 1);   /* 0 = nothing pending */
        else if (action == st.id.disp_act_dim) atomic_store(&st.dim, 1);
        else if (action == st.id.disp_act_mot) atomic_store(&st.mot, 1);
        else if (action == st.id.disp_act_hap) atomic_store(&st.hap, 1);
    } else if (scene_id == st.id.snd_scene) {
        if (action == st.id.snd_act_back) atomic_store(&st.want_page, st.id.settings_scene + 1);
        else if (action == st.id.snd_act_vol) atomic_store(&st.vol, value + 1);
        else if (action == st.id.snd_act_wake) atomic_store(&st.wake, 1);
    } else if (scene_id == st.id.about_scene) {
        if (action == st.id.about_act_back) atomic_store(&st.want_page, st.id.settings_scene + 1);
    }
}

static void wifi_on_call(uint16_t scene_id, uint16_t action, int32_t value)
{
    if (scene_id == st.id.wifi_scene) {
        if (action == st.id.wifi_act_back) atomic_store(&st.want_back, 1);
        else if (action == st.id.wifi_act_scan) atomic_store(&st.want_scan, 1);
        else if (action == st.id.wifi_act_row && value >= 100) atomic_store(&st.forget, value - 100 + 2);   /* long-press */
        else if (action == st.id.wifi_act_row) atomic_store(&st.row, value + 1);
        else if (action == st.id.wifi_act_phone) atomic_store(&st.want_phone, 1);
        else if (action == st.id.wifi_act_forget) atomic_store(&st.forget, value + 2);   /* -1 = current */
    } else if (scene_id == st.id.pass_scene) {
        if (action == st.id.pass_act_cancel) atomic_store(&st.want_cancel, 1);
        else if (action == st.id.pass_act_key) atomic_store(&st.kb_ok, 1);   /* only OK reaches the app */
    }
}

/* Wi-Fi event task. */
static void on_scan(const app_voice_wifi_ap_t *aps, int count, void *ctx)
{
    (void)ctx;
    portENTER_CRITICAL(&st.scan_lock);
    st.n_in = count < APP_VOICE_WIFI_SCAN_MAX ? count : APP_VOICE_WIFI_SCAN_MAX;
    memcpy(st.scan_in, aps, (size_t)st.n_in * sizeof(*aps));
    portEXIT_CRITICAL(&st.scan_lock);
    atomic_store(&st.scan_new, 1);
}

/* ---- UI task ---------------------------------------------------------------- */

/* Network names are UTF-8 (an iPhone's is "Name’s iPhone"); the label fonts are
 * ASCII, so turn smart quotes into plain ones and drop anything else outside it. */
static void shown(const char *in, char *out, size_t len)
{
    size_t j = 0;
    const unsigned char *s = (const unsigned char *)in;
    while (*s && j + 1 < len) {
        if (s[0] < 0x80) {
            out[j++] = (char)(s[0] >= ' ' ? s[0] : ' ');
            s++;
        } else if (s[0] == 0xE2 && s[1] == 0x80 && s[2] >= 0x98 && s[2] <= 0x9F) {
            out[j++] = s[2] <= 0x9B ? '\'' : '"';
            s += 3;
        } else {
            out[j++] = ' ';
            s++;
            while ((*s & 0xC0) == 0x80) {
                s++;
            }
        }
    }
    out[j] = '\0';
}

/* The network we're on right now, raw bytes, or "" when not connected. */
static void current_ssid(char out[33])
{
    wifi_ap_record_t ap;
    out[0] = '\0';
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        memcpy(out, ap.ssid, 32);
        out[32] = '\0';
    }
}

/* Setting "checked" from code moves the knob but leaves the track grey (GSP
 * 1.5.1; only a tap animates the fill), so paint the track to match. */
static void set_toggle(uint32_t key, bool on)
{
    esp_gsp_component_set_checked(st.ui, key, on);
    esp_gsp_component_set_property_color_rgb888(st.ui, key, st.id.toggle_track_prop, on ? 0xFF6539 : 0x3A3A3C);
}

static void paint_segments_n(const uint16_t *bg, const uint16_t *fg, const int *values, int n, int value)
{
    for (int i = 0; i < n; ++i) {
        const bool on = values[i] == value;
        esp_gsp_set_color(st.ui, bg[i], c565(on ? 0xF7F7F7 : 0x212829));
        esp_gsp_set_color(st.ui, fg[i], c565(on ? 0x080808 : 0xF7F7F7));
    }
}

static void paint_segments(const uint16_t bg[5], const uint16_t fg[5], int value)
{
    paint_segments_n(bg, fg, SEG_VALUES, 5, value);
}

static void paint_brightness(void)
{
    paint_segments_n(st.id.disp_seg_bg, st.id.disp_seg_fg, BR_VALUES, 6, st.p.auto_bright ? 0 : st.p.brightness);
}

/* Saved values from before the Vibe-style pages were sliders: snap to a segment. */
static int snap(int v)
{
    int best = SEG_VALUES[0];
    for (int i = 0; i < 5; ++i) {
        if (abs(SEG_VALUES[i] - v) < abs(best - v)) best = SEG_VALUES[i];
    }
    return best;
}

static void show_summaries(void)
{
    char buf[80] = "Not connected";
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        char raw[33];
        memcpy(raw, ap.ssid, 32);
        raw[32] = '\0';
        shown(raw, buf, sizeof(buf));
    }
    esp_gsp_set_text(st.ui, st.id.settings_wifi, buf);
    if (st.p.auto_bright) {
        snprintf(buf, sizeof(buf), "Brightness Auto \u00b7 Haptics %s", st.p.haptics ? "on" : "off");
    } else {
        snprintf(buf, sizeof(buf), "Brightness %d%% \u00b7 Haptics %s", st.p.brightness, st.p.haptics ? "on" : "off");
    }
    esp_gsp_set_text(st.ui, st.id.settings_disp, buf);
    snprintf(buf, sizeof(buf), "Volume %d%% \u00b7 Hey Grok %s", st.p.volume, st.p.wake_word ? "on" : "off");
    esp_gsp_set_text(st.ui, st.id.settings_snd, buf);
}

static void show_about(void)
{
    char buf[80];
    const esp_app_desc_t *d = esp_app_get_description();
    snprintf(buf, sizeof(buf), "%s \u00b7 %s", d->version, d->date);
    esp_gsp_set_text(st.ui, st.id.about_ver, buf);
    snprintf(buf, sizeof(buf), "Offline");
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        esp_netif_ip_info_t ip = { 0 };
        esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (n) {
            esp_netif_get_ip_info(n, &ip);
        }
        snprintf(buf, sizeof(buf), IPSTR " \u00b7 %d dBm", IP2STR(&ip.ip), ap.rssi);
    }
    esp_gsp_set_text(st.ui, st.id.about_net, buf);
    bsp_battery_status_t b;
    if (bsp_battery_read(&b) == ESP_OK) {
        snprintf(buf, sizeof(buf), "%d%% \u00b7 %d mV%s", b.state_of_charge > 100 ? 100 : b.state_of_charge,
                 b.voltage_mv, b.current_ma > 5 ? " \u00b7 charging" : "");
    } else {
        snprintf(buf, sizeof(buf), "Unavailable");
    }
    esp_gsp_set_text(st.ui, st.id.about_bat, buf);
    const int64_t up = esp_timer_get_time() / 1000000;
    if (up >= 3600) snprintf(buf, sizeof(buf), "%d h %d m", (int)(up / 3600), (int)(up / 60 % 60));
    else snprintf(buf, sizeof(buf), "%d m", (int)(up / 60));
    esp_gsp_set_text(st.ui, st.id.about_up, buf);
}

/* ---- Wi-Fi page (UI task) ---- */

/* Only touch a label when its text changes: rewriting a dozen labels every second
 * keeps the renderer busy for nothing. */
static char s_shown_text[16][44];
static void set_if_changed(int slot, uint16_t bind, const char *text)
{
    if (strncmp(s_shown_text[slot], text, sizeof(s_shown_text[0]) - 1) == 0 &&
        strlen(text) < sizeof(s_shown_text[0])) {
        return;
    }
    snprintf(s_shown_text[slot], sizeof(s_shown_text[0]), "%s", text);
    esp_gsp_set_text(st.ui, bind, text);
}

static int8_t s_row_shown[6] = { -1, -1, -1, -1, -1, -1 };
static int8_t s_cur_shown = -1;
static int s_row_ap[6];                          /* list row -> st.aps index (the current network is left out) */

static void wifi_rows(void)
{
    char buf[48], name[40], cur[33];
    current_ssid(cur);
    /* The network we're on gets its own card with the address, as in Vibe Mode. */
    const bool on = cur[0] != '\0';
    if (s_cur_shown != on) {
        s_cur_shown = on;
        esp_gsp_set_visible(st.ui, st.id.wifi_cur_vis, on);
    }
    if (on) {
        shown(cur, name, sizeof(name));
        set_if_changed(13, st.id.wifi_cur_name, name);
        esp_netif_ip_info_t ip = { 0 };
        esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (n) {
            esp_netif_get_ip_info(n, &ip);
        }
        snprintf(buf, sizeof(buf), "Connected \u00b7 " IPSTR, IP2STR(&ip.ip));
        set_if_changed(14, st.id.wifi_cur_ip, buf);
    }
    int row = 0;
    for (int k = 0; k < st.n_aps && row < 6; ++k) {
        const app_voice_wifi_ap_t *a = &st.aps[k];
        if (on && strcmp(cur, a->ssid) == 0) {
            continue;
        }
        s_row_ap[row] = k;
        shown(a->ssid, name, sizeof(name));
        set_if_changed(row, st.id.wifi_name[row], name);
        const char *q = a->rssi >= -55 ? "strong" : a->rssi >= -67 ? "good" : a->rssi >= -75 ? "fair" : "weak";
        snprintf(buf, sizeof(buf), "%s%s", a->known ? "Saved \u00b7 " : (a->secure ? "Secured \u00b7 " : "Open \u00b7 "), q);
        set_if_changed(6 + row, st.id.wifi_sig[row], buf);
        row++;
    }
    for (int i = 0; i < 6; ++i) {
        const bool vis = i < row;                /* empty cards stay hidden */
        if (s_row_shown[i] != vis) {
            s_row_shown[i] = vis;
            esp_gsp_set_visible(st.ui, st.id.wifi_vis[i], vis);
        }
        if (!vis) {
            s_row_ap[i] = -1;
        }
    }
}

static void wifi_status(void)
{
    if (esp_timer_get_time() < st.note_until_us) {
        return;                                  /* "Forgot X" stays up for a moment */
    }
    char s[64], name[64], cur[33], buf[80];
    current_ssid(cur);
    int others = 0;
    for (int k = 0; k < st.n_aps; ++k) {
        others += !(cur[0] && strcmp(cur, st.aps[k].ssid) == 0);
    }
    if (st.scanning && !st.n_aps) {
        snprintf(buf, sizeof(buf), "Scanning...");
    } else if (cur[0]) {
        /* Connected: the card above says so; the status line counts the rest. The
         * voice side's status text can lag a reconnect, so it isn't used here. */
        snprintf(buf, sizeof(buf), others == 1 ? "1 other network" : "%d other networks", others);
    } else {
        app_voice_wifi_status(s, sizeof(s));
        shown(s, name, sizeof(name));
        snprintf(buf, sizeof(buf), "%s", name);
    }
    set_if_changed(12, st.id.wifi_stat, buf);
}

static void wifi_scan(void)
{
    st.scanning = app_voice_wifi_scan(on_scan, NULL) == ESP_OK;
    if (!st.n_aps) {
        wifi_rows();
    }
}

static void wifi_join(const char *ssid, const char *pass)
{
    app_voice_wifi_join(ssid, pass);
    st.nav = true;
    esp_gsp_goto_scene(st.ui, st.id.wifi_scene, ESP_GSP_CROSS_FADE);
}

/* ---- phone setup over Bluetooth (UI task) ---- */

/* Bringing the controller up takes a moment: keep it off the UI task. */
static void ble_start_task(void *arg)
{
    (void)arg;
    app_ble_setup_start();
    vTaskDelete(NULL);
}

static void ble_tick(esp_gsp_handle_t ui)
{
    const bool on = st.current == st.id.ble_scene;
    if (atomic_exchange(&st.want_ble_back, 0) && on) {
        app_ble_setup_stop();
        st.nav = true;
        esp_gsp_goto_scene(ui, st.id.wifi_scene, ESP_GSP_SLIDE_RIGHT);
        return;
    }
    if (!on) {
        return;
    }
    static int64_t last;
    if (esp_timer_get_time() - last < 300 * 1000) {
        return;
    }
    last = esp_timer_get_time();
    const app_ble_state_t s = app_ble_state();
    char code[12] = "--- ---";
    const char *c = app_ble_code();
    if (s != APP_BLE_OFF && s != APP_BLE_NO_MEMORY && c[0]) {
        snprintf(code, sizeof(code), "%.3s %.3s", c, c + 3);
    }
    set_if_changed(15, st.id.ble_code, code);
    static const char *const text[] = {
        [APP_BLE_OFF] = "Starting Bluetooth...",
        [APP_BLE_WAITING] = "Waiting for your phone",
        [APP_BLE_CONNECTED] = "Phone connected",
        [APP_BLE_JOINING] = "Joining the network...",
        [APP_BLE_DONE] = "Connected. You can go back.",
        [APP_BLE_FAILED] = "Couldn't join: check the password",
        [APP_BLE_NO_MEMORY] = "Bluetooth is off in this build (memory)",
    };
    esp_gsp_set_text(ui, st.id.ble_stat, text[s]);
}

static void wifi_tick(esp_gsp_handle_t ui)
{
    const bool on_list = st.current == st.id.wifi_scene, on_pass = st.current == st.id.pass_scene;
    const int entered = atomic_exchange(&st.entered, 0);
    if (atomic_exchange(&st.want_wifi, 0) && st.current == st.id.settings_scene) {
        st.nav = true;
        esp_gsp_goto_scene(ui, st.id.wifi_scene, ESP_GSP_CROSS_FADE);
    }
    if (on_list && entered) {
        for (int i = 0; i < 16; ++i) {
            strcpy(s_shown_text[i], "\x01");     /* scene was rebuilt: repaint everything */
        }
        memset(s_row_shown, -1, sizeof(s_row_shown));
        s_cur_shown = -1;
        wifi_rows();
        wifi_status();
        wifi_scan();
    }
    if (on_pass && entered) {
        char buf[64], name[40] = "";
        if (st.sel < st.n_aps) {
            shown(st.aps[st.sel].ssid, name, sizeof(name));
        }
        snprintf(buf, sizeof(buf), "Password for %s", name);
        esp_gsp_set_text(ui, st.id.pass_name, buf);
        esp_gsp_keyboard_attach_ex(ui, st.id.pass_act_key, st.id.pass_text, 64);
    }
    if (atomic_exchange(&st.scan_new, 0)) {
        portENTER_CRITICAL(&st.scan_lock);
        st.n_aps = st.n_in;
        memcpy(st.aps, st.scan_in, (size_t)st.n_aps * sizeof(st.aps[0]));
        portEXIT_CRITICAL(&st.scan_lock);
        st.scanning = false;
        if (on_list) {
            wifi_rows();
        }
    }
    if (atomic_exchange(&st.want_scan, 0) && on_list) {
        wifi_scan();
    }
    int r = atomic_exchange(&st.row, 0);
    if (r && on_list && r - 1 < 6 && s_row_ap[r - 1] >= 0 && s_row_ap[r - 1] < st.n_aps) {
        st.sel = s_row_ap[r - 1];
        const app_voice_wifi_ap_t *a = &st.aps[st.sel];
        ESP_LOGI(TAG, "wifi row %d tapped (%s)", st.sel, a->known ? "saved" : a->secure ? "needs password" : "open");
        char cur[33];
        current_ssid(cur);
        if (cur[0] && strcmp(cur, a->ssid) == 0) {
            ESP_LOGI(TAG, "already on that network");
        } else if (a->known) {
            wifi_join(a->ssid, NULL);            /* keep the saved password */
            wifi_status();
        } else if (!a->secure) {
            wifi_join(a->ssid, "");
            wifi_status();
        } else {
            st.nav = true;
            esp_gsp_goto_scene(ui, st.id.pass_scene, ESP_GSP_CROSS_FADE);
        }
    }
    int f = atomic_exchange(&st.forget, 0);
    if (f && on_list) {
        char cur[33], ssid[33] = "", name[40], buf[80];
        current_ssid(cur);
        if (f == 1) {
            /* The pill on the current network: first tap asks, second forgets. */
            if (esp_timer_get_time() > st.forget_armed_us) {
                st.forget_armed_us = esp_timer_get_time() + 3000LL * 1000;
                esp_gsp_set_text(ui, st.id.wifi_forget_txt, "Sure?");
            } else {
                snprintf(ssid, sizeof(ssid), "%s", cur);
            }
        } else if (f - 2 < 6 && s_row_ap[f - 2] >= 0 && s_row_ap[f - 2] < st.n_aps) {
            snprintf(ssid, sizeof(ssid), "%s", st.aps[s_row_ap[f - 2]].ssid);   /* long-press on a row */
        }
        if (ssid[0]) {
            st.forget_armed_us = 0;
            esp_gsp_set_text(ui, st.id.wifi_forget_txt, "Forget");
            shown(ssid, name, sizeof(name));
            const esp_err_t err = app_voice_wifi_forget(ssid);
            snprintf(buf, sizeof(buf), err == ESP_OK ? "Forgot %s" :
                     err == ESP_ERR_NOT_SUPPORTED ? "%s is built in; it can't be forgotten" : "%s isn't saved", name);
            ESP_LOGI(TAG, "forget: %s", esp_err_to_name(err));
            set_if_changed(12, st.id.wifi_stat, buf);
            st.note_until_us = esp_timer_get_time() + 4000LL * 1000;
            if (err == ESP_OK) {
                for (int k = 0; k < st.n_aps; ++k) {
                    if (strcmp(st.aps[k].ssid, ssid) == 0) st.aps[k].known = false;
                }
                wifi_rows();
            }
        }
    }
    if (st.forget_armed_us && esp_timer_get_time() > st.forget_armed_us) {
        st.forget_armed_us = 0;
        esp_gsp_set_text(ui, st.id.wifi_forget_txt, "Forget");
    }
    if (atomic_exchange(&st.want_phone, 0) && on_list) {
        st.nav = true;
        esp_gsp_goto_scene(ui, st.id.ble_scene, ESP_GSP_SLIDE_LEFT);
    }
    ble_tick(ui);
    if (atomic_exchange(&st.kb_ok, 0) && on_pass) {
        char pw[72] = "";
        esp_gsp_keyboard_text(ui, pw, sizeof(pw));
        esp_gsp_keyboard_attach(ui, ESP_GSP_KEYBOARD_NONE, 0);
        if (st.sel < st.n_aps) {
            wifi_join(st.aps[st.sel].ssid, pw);
        }
        memset(pw, 0, sizeof(pw));
    }
    if (atomic_exchange(&st.want_cancel, 0) && on_pass) {
        esp_gsp_keyboard_attach(ui, ESP_GSP_KEYBOARD_NONE, 0);
        st.nav = true;
        esp_gsp_goto_scene(ui, st.id.wifi_scene, ESP_GSP_CROSS_FADE);
    }
    if (atomic_exchange(&st.want_back, 0) && on_list) {
        st.opening = true;                       /* a real return, not a stray swipe */
        esp_gsp_goto_scene(ui, st.id.settings_scene, ESP_GSP_CROSS_FADE);
    }
    static int64_t last;
    if (on_list && esp_timer_get_time() - last > 1000LL * 1000) {
        last = esp_timer_get_time();
        wifi_status();
        wifi_rows();                             /* move the "connected" tag when it changes */
    }
}

/* Room light 0..100 -> screen 15..100%: a dark room still gets a readable screen. */
static int auto_level(void)
{
    const int l = app_sense_light();
    return l < 0 ? st.p.brightness : 15 + l * 85 / 100;
}

int settings_day_brightness(void)
{
    return st.p.auto_bright && app_sense_present() ? auto_level() : st.p.brightness;
}

static void send_brightness(int v)
{
    if (v != st.shown_br) {
        st.shown_br = v;
        bsp_display_brightness_set(v);
    }
}

static void apply_brightness(void)
{
    if (!app_voice_night_active()) {
        st.idle = false;
        send_brightness(settings_day_brightness());
    }
}

/* Once a second: follow the room light on Auto, and dim when no one's around. */
static void light_tick(void)
{
    if (app_voice_night_active() || !app_sense_present()) {
        st.shown_br = -1;                        /* night mode owns the panel; resend after */
        return;
    }
    const int64_t now = esp_timer_get_time();
    int64_t seen = app_sense_last_motion_us();
    if (st.last_touch_us > seen) {
        seen = st.last_touch_us;
    }
    const bool idle = st.p.motion_wake && seen && now - seen > IDLE_AFTER_US && !is_util(st.current);
    if (idle != st.idle) {
        st.idle = idle;
        ESP_LOGI(TAG, "motion wake: %s", idle ? "nobody around, dimming" : "someone's here");
    }
    int target = idle ? IDLE_BRIGHTNESS : settings_day_brightness();
    if (st.shown_br >= 0 && !idle && st.shown_br > IDLE_BRIGHTNESS && abs(target - st.shown_br) > 4) {
        /* Auto follows the room gently: a few percent per second. */
        target = st.shown_br + (target > st.shown_br ? 4 : -4);
    }
    if (abs(target - st.shown_br) >= 2 || target == IDLE_BRIGHTNESS || st.shown_br < 0) {
        send_brightness(target);
    }
}

static void tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ctx;
    if (atomic_exchange(&st.want_open, 0) && st.current != st.id.settings_scene) {
        st.back_to = st.current;
        st.opening = true;
        esp_gsp_goto_scene(ui, st.id.settings_scene, ESP_GSP_CROSS_FADE);
    }
    if (atomic_exchange(&st.want_bounce, 0) && is_util(st.current) && st.current != st.id.settings_scene) {
        esp_gsp_goto_scene(ui, st.bounce_to, ESP_GSP_CROSS_FADE);
    }
    if (atomic_exchange(&st.want_close, 0) && is_page(st.current)) {
        st.nav = false;
        esp_gsp_goto_scene(ui, st.back_to, ESP_GSP_CROSS_FADE);
    }
    int page = atomic_exchange(&st.want_page, 0);
    if (page && is_page(st.current)) {
        st.nav = true;
        esp_gsp_goto_scene(ui, (uint16_t)(page - 1), ESP_GSP_SLIDE_LEFT);
    }
    int v;
    if ((v = atomic_exchange(&st.vol, 0))) {
        st.p.volume = v - 1;
        app_voice_set_volume(st.p.volume);
        paint_segments(st.id.snd_seg_bg, st.id.snd_seg_fg, st.p.volume);
        st.save_at_us = esp_timer_get_time() + SAVE_DELAY_US;
        st.beep_at_us = esp_timer_get_time() + 400LL * 1000;
    }
    if (st.beep_at_us && esp_timer_get_time() >= st.beep_at_us) {
        st.beep_at_us = 0;
        app_voice_beep(APP_VOICE_BEEP_COUNT);        /* one short tick at the new level */
    }
    if (st.br_pending) {
        st.br_pending = false;
        apply_brightness();
    }
    if ((v = atomic_exchange(&st.br, 0))) {
        if (v - 1 == 0) {
            st.p.auto_bright = true;             /* "Auto" */
        } else {
            st.p.auto_bright = false;
            st.p.brightness = v - 1 < 10 ? 10 : v - 1;
        }
        apply_brightness();
        paint_brightness();
        st.save_at_us = esp_timer_get_time() + SAVE_DELAY_US;
    }
    if (atomic_exchange(&st.mot, 0)) {
        bool on = st.p.motion_wake;
        esp_gsp_component_get_checked(ui, st.id.disp_key_mot, &on);
        st.p.motion_wake = on;
        set_toggle(st.id.disp_key_mot, on);
        st.save_at_us = esp_timer_get_time() + SAVE_DELAY_US;
    }
    static int64_t last_light;
    if (esp_timer_get_time() - last_light > 1000LL * 1000) {
        last_light = esp_timer_get_time();
        light_tick();
    }
    if (atomic_exchange(&st.wake, 0)) {
        bool on = st.p.wake_word;
        esp_gsp_component_get_checked(ui, st.id.snd_key_wake, &on);
        st.p.wake_word = on;
        set_toggle(st.id.snd_key_wake, on);
        app_voice_set_wake_word(on);
        st.save_at_us = esp_timer_get_time() + SAVE_DELAY_US;
    }
    if (atomic_exchange(&st.dim, 0)) {
        bool on = st.p.night_dim;
        esp_gsp_component_get_checked(ui, st.id.disp_key_dim, &on);
        st.p.night_dim = on;
        set_toggle(st.id.disp_key_dim, on);
        st.save_at_us = esp_timer_get_time() + SAVE_DELAY_US;
    }
    if (atomic_exchange(&st.hap, 0)) {
        bool on = st.p.haptics;
        esp_gsp_component_get_checked(ui, st.id.disp_key_hap, &on);
        st.p.haptics = on;
        set_toggle(st.id.disp_key_hap, on);
        if (on) {
            app_motion_tick();                       /* feel it the moment it's on */
        }
        st.save_at_us = esp_timer_get_time() + SAVE_DELAY_US;
    }
    if (st.save_at_us && esp_timer_get_time() >= st.save_at_us) {
        st.save_at_us = 0;
        save();
    }
    wifi_tick(ui);
    static int64_t last_wifi;
    if (esp_timer_get_time() - last_wifi > 5LL * 1000 * 1000) {
        if (st.current == st.id.settings_scene) {
            last_wifi = esp_timer_get_time();
            show_summaries();
        } else if (st.current == st.id.about_scene) {
            last_wifi = esp_timer_get_time();
            show_about();
        }
    }
}

void settings_scene_changed(uint16_t scene_id)
{
    const uint16_t prev = st.current;
    st.current = scene_id;
    if (is_util(scene_id) && scene_id != st.id.settings_scene) {
        ESP_LOGI(TAG, "scene %u from %u (%s)", scene_id, prev, st.nav ? "from settings" : "stray swipe: bouncing back");
        if (!st.nav) {
            /* A sideways swipe off the last screen can land here: these only open from settings. */
            st.bounce_to = prev == st.id.buddy_scene ? st.id.usage_scene : prev;   /* back from the eyes: round to usage */
            atomic_store(&st.want_bounce, 1);
            return;
        }
        st.nav = false;
        /* Each scene is rebuilt on arrival: put the saved values back on its controls. */
        if (scene_id == st.id.disp_scene) {
            paint_brightness();
            set_toggle(st.id.disp_key_mot, st.p.motion_wake);
            esp_gsp_set_text(st.ui, st.id.disp_mot_sub, !app_sense_present() ? "Needs the Interaction module"
                             : "Dims when no one is around");
            set_toggle(st.id.disp_key_dim, st.p.night_dim);
            set_toggle(st.id.disp_key_hap, st.p.haptics);
        } else if (scene_id == st.id.snd_scene) {
            paint_segments(st.id.snd_seg_bg, st.id.snd_seg_fg, st.p.volume);
            set_toggle(st.id.snd_key_wake, st.p.wake_word);
        } else if (scene_id == st.id.about_scene) {
            show_about();
        } else if (scene_id == st.id.ble_scene) {
            esp_gsp_set_text(st.ui, st.id.ble_name, app_ble_name());
            strcpy(s_shown_text[15], "\x01");
            if (app_ble_state() == APP_BLE_OFF || app_ble_state() >= APP_BLE_DONE) {
                xTaskCreateWithCaps(ble_start_task, "ble_start", 4096, NULL, 4, NULL, MALLOC_CAP_SPIRAM);
            }
        } else {
            atomic_store(&st.entered, 1);        /* Wi-Fi list or password */
        }
        return;
    }
    if (scene_id != st.id.settings_scene) {
        return;
    }
    if (is_util(prev)) {
        st.opening = true;                       /* back from one of its pages */
    }
    st.nav = false;
    if (!st.opening) {
        /* Settings is in the bundle, so a sideways swipe off the last screen can land
         * here: send it straight back. It only opens from the pull-down. */
        /* Past the last screen (usage), keep going round to the eyes. */
        st.back_to = prev == st.id.usage_scene ? st.id.buddy_scene : prev;
        atomic_store(&st.want_close, 1);
        return;
    }
    st.opening = false;
    show_summaries();
}

void settings_show(uint16_t scene)
{
    if (is_util(scene)) {
        if (!is_util(st.current)) {
            st.back_to = st.current;
        }
        st.opening = true;                       /* the settings list: a real open */
        st.nav = true;                           /* its pages: arrived from settings */
    }
    esp_gsp_goto_scene(st.ui, scene, ESP_GSP_CROSS_FADE);
}

bool settings_close(void)
{
    if (!is_page(st.current)) {
        return false;
    }
    atomic_store(&st.want_close, 1);
    return true;
}

/* A network from the phone: save it in the buddy's own list too. */
static void ble_on_wifi(const char *ssid, const char *password, void *ctx)
{
    (void)ctx;
    app_voice_wifi_join(ssid, password);
}

void settings_start(esp_gsp_handle_t ui, const app_buddy_screen_ids_t *ids)
{
    st.ui = ui;
    st.id = *ids;
    load();
    st.p.volume = snap(st.p.volume);             /* old slider values: land on a segment */
    st.p.brightness = snap(st.p.brightness);
    st.shown_br = -1;
    app_voice_set_volume(st.p.volume);
    app_voice_set_wake_word(st.p.wake_word);
    /* Not here: this runs on the main task, and a panel command sent while the UI
     * task is pushing a frame collides on the SPI bus (assert in
     * spi_device_release_bus, or a hung display). The first tick applies it. */
    st.br_pending = true;
    const app_ble_config_t ble = { .on_wifi = ble_on_wifi };
    app_ble_init(&ble);
    esp_gsp_set_input_interceptor(ui, intercept, NULL);
    if (!esp_gsp_timer_create(ui, 50, tick, NULL)) {
        ESP_LOGE(TAG, "no UI timer left (raise CONFIG_ESP_GSP_MAX_TIMERS)");
    }
    ESP_LOGI(TAG, "pull down from the top for settings");
}
