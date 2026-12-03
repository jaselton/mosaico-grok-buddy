// SPDX-License-Identifier: Apache-2.0
/*
 * Grok Bot hand-off through the grok-buddy-relay Worker.
 * One task owns all relay HTTP: it sends queued tasks (POST /task) and polls
 * for answers (GET /results) - every few seconds while a task is outstanding,
 * otherwise once a minute. Results are reported through the callback.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "voice_internal.h"
#include "app_camera.h"

static const char *TAG = "voice_bot";

#define URL_MAX        160
#define AUTH_MAX       96
#define RESP_MAX       (16 * 1024)
#define POLL_ACTIVE_MS 4000
#define POLL_IDLE_MS   60000
#define OUTSTANDING_MS (20 * 60 * 1000)   /* stop fast polling after 20 min */
#define HTTP_TIMEOUT_MS 15000

typedef struct {
    char call_id[VOICE_CALL_ID_MAX];
    char *task;          /* task text, or the question for a look */
    bool look;
} job_t;

static struct {
    char base[URL_MAX];
    char auth[AUTH_MAX];
    QueueHandle_t q;
    voice_bot_cb_t cb;
    void *ctx;
    int64_t outstanding_until_us;
    char *resp;
    size_t resp_len;
    volatile bool summary_wanted;
    voice_summary_cb_t summary_cb;
    void *summary_ctx;
    volatile bool calendar_wanted;
    voice_summary_cb_t calendar_cb;
    void *calendar_ctx;
    volatile bool weather_wanted, rain_wanted, cards_wanted, answer_pending;
    voice_summary_cb_t cards_cb;
    void *cards_ctx;
    char answer_body[96];
    voice_rain_cb_t rain_cb;
    void *rain_ctx;
    voice_summary_cb_t weather_cb;
    void *weather_ctx;
    volatile bool air_wanted;
    voice_summary_cb_t air_cb;
    void *air_ctx;
    float home_lat, home_lon;
    bool have_home;
    uint8_t air_feed;          /* feed to try first: 0 adsb.fi, 1 adsb.lol */
    char *feed;                /* raw ADS-B response (PSRAM) */
    size_t feed_len;
} b;

#define FEED_MAX   (128 * 1024)
#define AIR_NM     14          /* radar corners are 13.6 nm out */
#define AIR_ROWS   14

static esp_err_t on_http(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
        const size_t room = RESP_MAX - 1 - b.resp_len;
        const size_t n = (size_t)e->data_len < room ? (size_t)e->data_len : room;
        memcpy(b.resp + b.resp_len, e->data, n);
        b.resp_len += n;
    }
    return ESP_OK;
}

static esp_err_t on_feed(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
        const size_t room = FEED_MAX - 1 - b.feed_len;
        const size_t n = (size_t)e->data_len < room ? (size_t)e->data_len : room;
        memcpy(b.feed + b.feed_len, e->data, n);
        b.feed_len += n;
    }
    return ESP_OK;
}

/* Perform one request; returns HTTP status (0 on transport failure). */
static int request(esp_http_client_method_t method, const char *path, const char *body)
{
    char url[URL_MAX + 16];
    snprintf(url, sizeof(url), "%s%s", b.base, path);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_http,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return 0;
    }
    esp_http_client_set_header(c, "Authorization", b.auth);
    if (body) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
        esp_http_client_set_post_field(c, body, (int)strlen(body));
    }
    b.resp_len = 0;
    const esp_err_t err = esp_http_client_perform(c);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(c) : 0;
    esp_http_client_cleanup(c);
    b.resp[b.resp_len] = '\0';
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s failed: %s", path, esp_err_to_name(err));
    }
    return status;
}

static void send_job(job_t *j)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "task", j->task);
    char *body = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    const int status = body ? request(HTTP_METHOD_POST, "/task", body) : 0;
    cJSON_free(body);
    const bool ok = status >= 200 && status < 300;
    ESP_LOGI(TAG, "task sent: HTTP %d %s", status, ok ? "" : b.resp);
    if (ok) {
        b.outstanding_until_us = esp_timer_get_time() + (int64_t)OUTSTANDING_MS * 1000;
    }
    b.cb(ok ? VOICE_BOT_SENT : VOICE_BOT_SEND_FAILED, j->call_id, NULL, b.ctx);
}

/* Photo -> relay /look (vision model) -> tool output JSON for Grok. */
static void do_look(job_t *j)
{
    char out[1200];
    uint8_t *jpg = NULL;
    size_t len = 0;
    const esp_err_t cam = app_camera_capture_jpeg(&jpg, &len);
    if (cam != ESP_OK) {
        snprintf(out, sizeof(out), "{\"status\":\"failed\",\"reason\":\"%s\"}",
                 cam == ESP_ERR_NOT_FOUND ? "no camera is plugged in" : "the camera didn't take a picture");
        b.cb(VOICE_BOT_LOOK_DONE, j->call_id, out, b.ctx);
        return;
    }
    /* The question travels in a header: printable ASCII only, short. */
    char q[300];
    size_t k = 0;
    for (const char *p = j->task ? j->task : ""; *p && k < sizeof(q) - 1; ++p) {
        q[k++] = (*p >= 32 && *p < 127) ? *p : ' ';
    }
    q[k] = '\0';
    char url[URL_MAX + 16];
    snprintf(url, sizeof(url), "%s/look", b.base);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 30000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_http,
        .disable_auto_redirect = true,
    };
    int status = 0;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c) {
        esp_http_client_set_header(c, "Authorization", b.auth);
        esp_http_client_set_header(c, "Content-Type", "image/jpeg");
        esp_http_client_set_header(c, "X-Question", q);
        esp_http_client_set_post_field(c, (const char *)jpg, (int)len);
        b.resp_len = 0;
        const esp_err_t err = esp_http_client_perform(c);
        status = err == ESP_OK ? esp_http_client_get_status_code(c) : 0;
        esp_http_client_cleanup(c);
        b.resp[b.resp_len] = '\0';
    }
    heap_caps_free(jpg);
    ESP_LOGI(TAG, "look: %u byte photo, HTTP %d", (unsigned)len, status);
    cJSON *root = status == 200 ? cJSON_Parse(b.resp) : NULL;
    const cJSON *ans = root ? cJSON_GetObjectItemCaseSensitive(root, "answer") : NULL;
    cJSON *o = cJSON_CreateObject();
    if (cJSON_IsString(ans)) {
        cJSON_AddStringToObject(o, "status", "ok");
        cJSON_AddStringToObject(o, "what_the_camera_sees", ans->valuestring);
    } else {
        cJSON_AddStringToObject(o, "status", "failed");
        cJSON_AddStringToObject(o, "reason", status == 402 ? "Grok credits are used up" :
                                status == 429 ? "too many looks today" : "couldn't reach the vision model");
    }
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    cJSON_Delete(root);
    snprintf(out, sizeof(out), "%s", txt ? txt : "{\"status\":\"failed\"}");
    cJSON_free(txt);
    b.cb(VOICE_BOT_LOOK_DONE, j->call_id, out, b.ctx);
}

static void poll_results(void)
{
    const int status = request(HTTP_METHOD_GET, "/results", NULL);
    if (status != 200) {
        return;
    }
    cJSON *root = cJSON_Parse(b.resp);
    const cJSON *arr = root ? cJSON_GetObjectItemCaseSensitive(root, "results") : NULL;
    const cJSON *r;
    cJSON_ArrayForEach(r, arr) {
        const cJSON *text = cJSON_GetObjectItemCaseSensitive(r, "text");
        const cJSON *st = cJSON_GetObjectItemCaseSensitive(r, "status");
        const char *status = cJSON_IsString(st) ? st->valuestring : "done";
        if (!strcmp(status, "working") || !cJSON_IsString(text) || !text->valuestring[0]) {
            continue;
        }
        const bool attention = !strcmp(status, "attention");
        ESP_LOGI(TAG, "bot %s (%u chars)", attention ? "needs attention" : "answered",
                 (unsigned)strlen(text->valuestring));
        b.cb(attention ? VOICE_BOT_ATTENTION : VOICE_BOT_RESULT, "", text->valuestring, b.ctx);
    }
    cJSON_Delete(root);
}

static void fetch_summary(void)
{
    b.summary_wanted = false;
    const int status = request(HTTP_METHOD_GET, "/summary", NULL);
    if (b.summary_cb) {
        b.summary_cb(status == 200 ? b.resp : NULL, b.summary_ctx);
    }
}

static void fetch_weather(void)
{
    b.weather_wanted = false;
    const int status = request(HTTP_METHOD_GET, "/weather", NULL);
    if (b.weather_cb) {
        b.weather_cb(status == 200 ? b.resp : NULL, b.weather_ctx);
    }
}

static void fetch_cards(void)
{
    b.cards_wanted = false;
    const int status = request(HTTP_METHOD_GET, "/cards", NULL);
    if (b.cards_cb) {
        b.cards_cb(status == 200 ? b.resp : NULL, b.cards_ctx);
    }
}

static void post_answer(void)
{
    char body[sizeof(b.answer_body)];
    strlcpy(body, b.answer_body, sizeof(body));
    b.answer_pending = false;
    const int status = request(HTTP_METHOD_POST, "/card-answer", body);
    if (status != 200) {
        ESP_LOGW(TAG, "/card-answer HTTP %d", status);
    }
}

/* Rain radar (relay GET /rain, binary, about 50 KB) into the feed buffer; the callback copies what it needs. */
static void fetch_rain(void)
{
    b.rain_wanted = false;
    char url[URL_MAX + 16];
    snprintf(url, sizeof(url), "%s/rain", b.base);
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_feed,
        .buffer_size = 2048,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return;
    }
    esp_http_client_set_header(c, "Authorization", b.auth);
    b.feed_len = 0;
    const esp_err_t err = esp_http_client_perform(c);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(c) : 0;
    esp_http_client_cleanup(c);
    if (status != 200) {
        ESP_LOGW(TAG, "/rain: %s HTTP %d", esp_err_to_name(err), status);
    }
    if (b.rain_cb) {
        b.rain_cb(status == 200 ? (const uint8_t *)b.feed : NULL, status == 200 ? b.feed_len : 0, b.rain_ctx);
    }
}

static void fetch_calendar(void)
{
    b.calendar_wanted = false;
    const int status = request(HTTP_METHOD_GET, "/calendar", NULL);
    if (b.calendar_cb) {
        b.calendar_cb(status == 200 ? b.resp : NULL, b.calendar_ctx);
    }
}

/* ---- airspace (radar screen) ----------------------------------------------- */

/* Community ADS-B feeds refuse Cloudflare, so the device asks them directly
 * (only while the radar shows, every 10 s), then the relay labels the list. */
static bool get_home(void)
{
    if (b.have_home) {
        return true;
    }
    if (request(HTTP_METHOD_GET, "/home", NULL) != 200) {
        return false;
    }
    cJSON *o = cJSON_Parse(b.resp);
    const cJSON *la = cJSON_GetObjectItemCaseSensitive(o, "lat"), *lo = cJSON_GetObjectItemCaseSensitive(o, "lon");
    if (cJSON_IsNumber(la) && cJSON_IsNumber(lo)) {
        b.home_lat = (float)la->valuedouble;
        b.home_lon = (float)lo->valuedouble;
        b.have_home = true;
    }
    cJSON_Delete(o);
    return b.have_home;
}

static bool get_feed(int which)
{
    char url[128];
    if (which == 0) {
        snprintf(url, sizeof(url), "https://opendata.adsb.fi/api/v2/lat/%.4f/lon/%.4f/dist/%d", b.home_lat, b.home_lon, AIR_NM);
    } else {
        snprintf(url, sizeof(url), "https://api.adsb.lol/v2/point/%.4f/%.4f/%d", b.home_lat, b.home_lon, AIR_NM);
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 8000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_feed,
        .buffer_size = 2048,
        .user_agent = "grok-desk-buddy/1.0 (private desk display; polls every 10 s while the radar shows)",
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return false;
    }
    b.feed_len = 0;
    const esp_err_t err = esp_http_client_perform(c);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(c) : 0;
    esp_http_client_cleanup(c);
    b.feed[b.feed_len] = '\0';
    if (status != 200) {
        ESP_LOGW(TAG, "air feed %d: %s HTTP %d", which, esp_err_to_name(err), status);
    }
    return status == 200 && b.feed_len < FEED_MAX - 1;
}

typedef struct {
    const char *hex, *cs, *type, *reg, *desc, *cat;
    float x, y, d;
    int trk, alt100, gs, vr;
} air_row_t;

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

static bool jnum(const cJSON *o, const char *k, double *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (!cJSON_IsNumber(v)) {
        return false;
    }
    *out = v->valuedouble;
    return true;
}

static void fetch_air(void)
{
    b.air_wanted = false;
    char *out = NULL;
    if (!get_home()) {
        goto done;
    }
    bool ok = false;
    for (int k = 0; k < 2 && !ok; ++k) {
        const int f = (b.air_feed + k) % 2;
        ok = get_feed(f);
        if (!ok) {
            b.air_feed = (uint8_t)((f + 1) % 2);
        }
    }
    if (!ok) {
        goto done;
    }
    /* Small allocations land in internal RAM, which the display needs: never
     * parse the whole feed at once. Walk the aircraft array and parse one
     * aircraft object at a time, keeping only the numbers and short strings. */
    /* Scratch in PSRAM: internal RAM is the display's headroom. */
    static air_row_t *r;
    static char (*strs)[6][24];
    if (!r) {
        r = heap_caps_calloc(64, sizeof(*r), MALLOC_CAP_SPIRAM);
        strs = heap_caps_calloc(64, sizeof(*strs), MALLOC_CAP_SPIRAM);
    }
    if (!r || !strs) {
        goto done;
    }
    int n = 0;
    const float k = cosf(b.home_lat * (float)M_PI / 180.0f);
    const char *arr = strstr(b.feed, "\"aircraft\"");
    if (!arr) {
        arr = strstr(b.feed, "\"ac\"");
    }
    arr = arr ? strchr(arr, '[') : NULL;
    const char *q = arr ? arr + 1 : NULL;
    while (q && *q && n < 64) {
        while (*q && *q != '{' && *q != ']') {
            ++q;
        }
        if (*q != '{') {
            break;
        }
        const char *start = q;
        int depth = 0;
        bool in_str = false;
        for (; *q; ++q) {
            if (in_str) {
                if (*q == '\\' && q[1]) {
                    ++q;
                } else if (*q == '"') {
                    in_str = false;
                }
            } else if (*q == '"') {
                in_str = true;
            } else if (*q == '{') {
                ++depth;
            } else if (*q == '}' && --depth == 0) {
                ++q;
                break;
            }
        }
        if (depth) {
            break;   /* truncated */
        }
        cJSON *a = cJSON_ParseWithLength(start, (size_t)(q - start));
        if (!a) {
            continue;
        }
        double lat, lon, v;
        if (!jnum(a, "lat", &lat) || !jnum(a, "lon", &lon) || !*jstr(a, "hex") ||
            (jnum(a, "seen_pos", &v) && v > 60) || cJSON_IsString(cJSON_GetObjectItemCaseSensitive(a, "alt_baro"))) {
            cJSON_Delete(a);   /* no position, stale, or on the ground */
            continue;
        }
        air_row_t *p = &r[n];
        p->x = ((float)lon - b.home_lon) * 60.0f * k;
        p->y = ((float)lat - b.home_lat) * 60.0f;
        p->d = hypotf(p->x, p->y);
        if (p->d > AIR_NM) {
            cJSON_Delete(a);
            continue;
        }
        const char *src[6] = { jstr(a, "hex"), jstr(a, "flight"), jstr(a, "t"), jstr(a, "r"), jstr(a, "desc"), jstr(a, "category") };
        for (int i = 0; i < 6; ++i) {
            strlcpy(strs[n][i], src[i], sizeof(strs[n][i]));
        }
        p->hex = strs[n][0];
        p->type = strs[n][2];
        p->reg = strs[n][3];
        p->desc = strs[n][4];
        p->cat = strs[n][5];
        p->cs = *strs[n][1] ? strs[n][1] : (*p->reg ? p->reg : p->hex);
        p->alt100 = jnum(a, "alt_baro", &v) || jnum(a, "alt_geom", &v) ? (int)lround(v / 100.0) : -1;
        p->gs = jnum(a, "gs", &v) ? (int)lround(v) : -1;
        p->trk = jnum(a, "track", &v) ? ((int)lround(v) + 360) % 360 : -1;
        double vr = 0;
        if (!jnum(a, "baro_rate", &vr)) {
            jnum(a, "geom_rate", &vr);
        }
        p->vr = vr <= -300 ? -1 : (vr >= 300 ? 1 : 0);
        cJSON_Delete(a);
        ++n;
    }
    for (int i = 1; i < n; ++i) {   /* closest first */
        air_row_t t = r[i];
        int j = i - 1;
        while (j >= 0 && r[j].d > t.d) {
            r[j + 1] = r[j];
            --j;
        }
        r[j + 1] = t;
    }
    if (n > AIR_ROWS) {
        n = AIR_ROWS;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON *rows = cJSON_AddArrayToObject(o, "p");
    for (int i = 0; i < n; ++i) {
        char cs[10];
        strlcpy(cs, r[i].cs, sizeof(cs));
        for (char *q = cs + strlen(cs); q > cs && q[-1] == ' ';) {
            *--q = '\0';
        }
        cJSON *q = cJSON_CreateArray();
        cJSON_AddItemToArray(q, cJSON_CreateString(r[i].hex));
        cJSON_AddItemToArray(q, cJSON_CreateString(cs));
        cJSON_AddItemToArray(q, cJSON_CreateNumber(lroundf(r[i].x * 10)));
        cJSON_AddItemToArray(q, cJSON_CreateNumber(lroundf(r[i].y * 10)));
        cJSON_AddItemToArray(q, cJSON_CreateNumber(r[i].trk));
        cJSON_AddItemToArray(q, cJSON_CreateNumber(r[i].alt100));
        cJSON_AddItemToArray(q, cJSON_CreateNumber(r[i].gs));
        cJSON_AddItemToArray(q, cJSON_CreateNumber(r[i].vr));
        cJSON_AddItemToArray(q, cJSON_CreateString(r[i].type));
        cJSON_AddItemToArray(q, cJSON_CreateString(r[i].reg));
        cJSON_AddItemToArray(q, cJSON_CreateString(r[i].desc));
        cJSON_AddItemToArray(q, cJSON_CreateString(r[i].cat));
        cJSON_AddItemToArray(rows, q);
    }
    char *body = cJSON_PrintUnformatted(o);
    /* Labels are a bonus: the radar still shows traffic if the relay is slow. */
    if (body && n && request(HTTP_METHOD_POST, "/air", body) == 200) {
        cJSON *lab = cJSON_Parse(b.resp);
        cJSON *rr = cJSON_DetachItemFromObjectCaseSensitive(lab, "r");
        if (rr) {
            cJSON_AddItemToObject(o, "r", rr);
        }
        cJSON_Delete(lab);
    }
    cJSON_free(body);
    out = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
done:
    if (b.air_cb) {
        b.air_cb(out, b.air_ctx);
    }
    cJSON_free(out);
}

static void bot_task(void *arg)
{
    (void)arg;
    int64_t next_poll_us = esp_timer_get_time() + 10LL * 1000 * 1000;
    for (;;) {
        job_t j;
        if (xQueueReceive(b.q, &j, pdMS_TO_TICKS(500)) == pdTRUE) {
            if (j.look) {
                if (voice_wifi_wait_connected(5000)) {
                    do_look(&j);
                } else {
                    b.cb(VOICE_BOT_LOOK_DONE, j.call_id, "{\"status\":\"failed\",\"reason\":\"no Wi-Fi\"}", b.ctx);
                }
                heap_caps_free(j.task);
                continue;
            }
            if (voice_wifi_wait_connected(5000)) {
                send_job(&j);
            } else {
                b.cb(VOICE_BOT_SEND_FAILED, j.call_id, NULL, b.ctx);
            }
            heap_caps_free(j.task);
            next_poll_us = esp_timer_get_time() + (int64_t)POLL_ACTIVE_MS * 1000;
            continue;
        }
        if (b.summary_wanted && voice_wifi_wait_connected(0)) {
            fetch_summary();
        }
        if (b.weather_wanted && voice_wifi_wait_connected(0)) {
            fetch_weather();
        }
        if (b.answer_pending && voice_wifi_wait_connected(0)) {
            post_answer();
        }
        if (b.cards_wanted && voice_wifi_wait_connected(0)) {
            fetch_cards();
        }
        if (b.rain_wanted && voice_wifi_wait_connected(0)) {
            fetch_rain();
        }
        if (b.calendar_wanted && voice_wifi_wait_connected(0)) {
            fetch_calendar();
        }
        if (b.air_wanted && voice_wifi_wait_connected(0)) {
            fetch_air();
        }
        const int64_t now = esp_timer_get_time();
        if (now >= next_poll_us) {
            if (voice_wifi_wait_connected(0)) {
                poll_results();
            }
            const bool active = now < b.outstanding_until_us;
            next_poll_us = esp_timer_get_time() + (int64_t)(active ? POLL_ACTIVE_MS : POLL_IDLE_MS) * 1000;
        }
    }
}

esp_err_t voice_bot_start(const char *base_url, const char *token, voice_bot_cb_t cb, void *ctx)
{
    if (!base_url || !token || !cb || strlen(base_url) >= URL_MAX || strlen(token) + 8 >= AUTH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(b.base, sizeof(b.base), "%s", base_url);
    size_t n = strlen(b.base);
    while (n && b.base[n - 1] == '/') {
        b.base[--n] = '\0';
    }
    snprintf(b.auth, sizeof(b.auth), "Bearer %s", token);
    b.cb = cb;
    b.ctx = ctx;
    b.resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    b.feed = heap_caps_malloc(FEED_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    b.q = xQueueCreate(4, sizeof(job_t));
    if (!b.resp || !b.feed || !b.q) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreateWithCaps(bot_task, "voice_bot", 12288, NULL, 4, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Grok Bot relay ready");
    return ESP_OK;
}

bool voice_bot_send(const char *call_id, const char *task)
{
    if (!b.q || !task) {
        return false;
    }
    job_t j = { 0 };
    snprintf(j.call_id, sizeof(j.call_id), "%s", call_id ? call_id : "");
    const size_t n = strlen(task) + 1;
    j.task = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!j.task) {
        return false;
    }
    memcpy(j.task, task, n);
    if (xQueueSend(b.q, &j, 0) != pdTRUE) {
        heap_caps_free(j.task);
        return false;
    }
    return true;
}

bool voice_bot_look(const char *call_id, const char *question)
{
    if (!b.q) {
        return false;
    }
    job_t j = { .look = true };
    snprintf(j.call_id, sizeof(j.call_id), "%s", call_id ? call_id : "");
    const char *qs = question ? question : "";
    const size_t n = strlen(qs) + 1;
    j.task = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!j.task) {
        return false;
    }
    memcpy(j.task, qs, n);
    if (xQueueSend(b.q, &j, 0) != pdTRUE) {
        heap_caps_free(j.task);
        return false;
    }
    return true;
}

void voice_bot_set_summary_cb(voice_summary_cb_t cb, void *ctx)
{
    b.summary_ctx = ctx;
    b.summary_cb = cb;
}

void voice_bot_request_summary(void)
{
    b.summary_wanted = true;
}

void voice_bot_set_weather_cb(voice_summary_cb_t cb, void *ctx)
{
    b.weather_ctx = ctx;
    b.weather_cb = cb;
}

void voice_bot_set_calendar_cb(voice_summary_cb_t cb, void *ctx)
{
    b.calendar_ctx = ctx;
    b.calendar_cb = cb;
}

void voice_bot_request_calendar(void)
{
    b.calendar_wanted = true;
}

void voice_bot_request_weather(void)
{
    b.weather_wanted = true;
}

void voice_bot_set_cards_cb(voice_summary_cb_t cb, void *ctx)
{
    b.cards_ctx = ctx;
    b.cards_cb = cb;
}

void voice_bot_request_cards(void)
{
    b.cards_wanted = true;
}

void voice_bot_answer_card(const char *id, int pick)
{
    snprintf(b.answer_body, sizeof(b.answer_body), "{\"id\":\"%.40s\",\"pick\":%d}", id ? id : "", pick);
    b.answer_pending = true;
}

void voice_bot_set_rain_cb(voice_rain_cb_t cb, void *ctx)
{
    b.rain_ctx = ctx;
    b.rain_cb = cb;
}

void voice_bot_request_rain(void)
{
    b.rain_wanted = true;
}

void voice_bot_set_air_cb(voice_summary_cb_t cb, void *ctx)
{
    b.air_ctx = ctx;
    b.air_cb = cb;
}

void voice_bot_request_air(void)
{
    b.air_wanted = true;
}
