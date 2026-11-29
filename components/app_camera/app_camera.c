// SPDX-License-Identifier: Apache-2.0
#include "app_camera.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_enc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "linux/videodev2.h"
#include "mosaico_module_camera.h"

static const char *TAG = "app_camera";

#define TARGET_LONG_SIDE 640
#define BUF_ALIGN        128
#define JPEG_MAX         (200 * 1024)
#define JPEG_QUALITY     75
#define SETTLE_FRAMES    4     /* let auto-exposure settle after power-up */
#define FRAME_TIMEOUT_MS 2500

static struct {
    bool ready;
    volatile bool present;
    SemaphoreHandle_t lock;
    ppa_client_handle_t ppa;
} c;

/* Watcher state (see the bottom of the file). */
static struct {
    atomic_bool want, pause;
    bool full_res;            /* the light watch mode failed once: stay on the default */
    TaskHandle_t task;
    app_camera_watch_cb_t cb;
    void *ctx;
} wt;

/* Look at the left slot once; the module manager (two tasks with internal-RAM
 * stacks and a 250 ms scan) runs only for this and during a capture. */
static bool identify(void)
{
    if (mosaico_module_mgr_init(NULL) != ESP_OK) {
        return false;
    }
    bool found = false;
    for (int i = 0; i < 20; ++i) {   /* debounce + descriptor read take ~1 s */
        mosaico_module_mgr_info_t info;
        if (mosaico_module_mgr_get_info(MOSAICO_MODULE_MGR_SLOT_LEFT, &info) == ESP_OK) {
            if (info.presence == MOSAICO_MODULE_PRESENCE_ABSENT) {
                break;
            }
            if (info.presence == MOSAICO_MODULE_PRESENCE_PRESENT &&
                    info.descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID) {
                found = info.eeprom.board_type == MOSAICO_BOARD_TYPE_CAMERA;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    mosaico_module_mgr_deinit();
    return found;
}

esp_err_t app_camera_init(void)
{
    if (c.ready) {
        return ESP_OK;
    }
    c.lock = xSemaphoreCreateMutex();
    if (!c.lock) {
        return ESP_ERR_NO_MEM;
    }
    c.ready = true;
    c.present = identify();
    ESP_LOGI(TAG, "%s", c.present ? "camera module found (left slot)" : "no camera module; look is off");
    return ESP_OK;
}

bool app_camera_present(void)
{
    return c.ready && c.present;
}

static esp_err_t convert(const mosaico_camera_frame_t *fr, uint16_t *out, size_t out_size, int *ow, int *oh)
{
    if (fr->pixel_format != V4L2_PIX_FMT_UYVY) {
        ESP_LOGE(TAG, "unexpected pixel format 0x%08" PRIx32, fr->pixel_format);
        return ESP_ERR_NOT_SUPPORTED;
    }
    const uint32_t bpl = fr->bytes_per_line ? fr->bytes_per_line : fr->width * 2U;
    const uint32_t longer = fr->width > fr->height ? fr->width : fr->height;
    /* PPA scales in 1/16 steps: round down so the output fits. */
    float scale = floorf((float)TARGET_LONG_SIDE / (float)longer * 16.0f) / 16.0f;
    if (scale <= 0) {
        scale = 1.0f / 16.0f;
    }
    if (scale > 1.0f) {
        scale = 1.0f;
    }
    const int sw = ((int)(fr->width * scale)) & ~1;
    const int sh = ((int)(fr->height * scale)) & ~1;
    /* Rotated a quarter turn (the sensor sits sideways in the slot). */
    *ow = sh;
    *oh = sw;
    if ((size_t)(*ow) * (*oh) * 2 > out_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_cache_msync((void *)fr->data, fr->size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    esp_cache_msync(out, out_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = fr->data,
            .pic_w = bpl / 2U,
            .pic_h = fr->height,
            .block_w = fr->width,
            .block_h = fr->height,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_YUV422_UYVY,
            .yuv_range = PPA_COLOR_RANGE_LIMIT,
            .yuv_std = PPA_COLOR_CONV_STD_RGB_YUV_BT601,
        },
        .out = {
            .buffer = out,
            .buffer_size = out_size,
            .pic_w = (uint32_t)*ow,
            .pic_h = (uint32_t)*oh,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_270,
        .scale_x = scale,
        .scale_y = scale,
        .mirror_x = false,
        .mirror_y = true,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    esp_err_t err = ppa_do_scale_rotate_mirror(c.ppa, &op);
    if (err == ESP_OK) {
        esp_cache_msync(out, out_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    return err;
}

static esp_err_t encode(const uint16_t *rgb, int w, int h, uint8_t **jpeg, size_t *len)
{
    uint8_t *buf = heap_caps_malloc(JPEG_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
    cfg.width = w;
    cfg.height = h;
    cfg.src_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    cfg.subsampling = JPEG_SUBSAMPLE_420;
    cfg.quality = JPEG_QUALITY;
    jpeg_enc_handle_t enc = NULL;
    int out = 0;
    jpeg_error_t jr = jpeg_enc_open(&cfg, &enc);
    if (jr == JPEG_ERR_OK) {
        jr = jpeg_enc_process(enc, (const uint8_t *)rgb, w * h * 2, buf, JPEG_MAX, &out);
        jpeg_enc_close(enc);
    }
    if (jr != JPEG_ERR_OK || out <= 0) {
        heap_caps_free(buf);
        ESP_LOGE(TAG, "JPEG encode failed: %d", jr);
        return ESP_FAIL;
    }
    *jpeg = buf;
    *len = (size_t)out;
    return ESP_OK;
}

esp_err_t app_camera_capture_jpeg(uint8_t **jpeg, size_t *len)
{
    *jpeg = NULL;
    *len = 0;
    if (!c.ready) {
        return ESP_ERR_NOT_FOUND;
    }
    atomic_store(&wt.pause, true);              /* the watcher hands over the camera */
    if (wt.task) {
        xTaskNotifyGive(wt.task);
    }
    xSemaphoreTake(c.lock, portMAX_DELAY);
    const ppa_client_config_t pcfg = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1 };
    if (ppa_register_client(&pcfg, &c.ppa) != ESP_OK) {
        xSemaphoreGive(c.lock);
        atomic_store(&wt.pause, false);
        return ESP_ERR_NO_MEM;
    }
    const size_t out_size = (TARGET_LONG_SIDE * TARGET_LONG_SIDE * 2 + BUF_ALIGN - 1) & ~(size_t)(BUF_ALIGN - 1);
    uint16_t *rgb = heap_caps_aligned_calloc(BUF_ALIGN, 1, out_size,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    mosaico_camera_handle_t cam = NULL;
    mosaico_camera_config_t cfg = MOSAICO_CAMERA_DEFAULT_CONFIG();
    cfg.slot = MOSAICO_MODULE_MGR_SLOT_LEFT;
    cfg.frame_timeout_ms = FRAME_TIMEOUT_MS;   /* the SC101IOT can be slow to deliver its first frame */
    esp_err_t err = rgb ? mosaico_camera_new(&cfg, &cam) : ESP_ERR_NO_MEM;
    if (rgb) {
        c.present = err == ESP_OK;   /* plugged or unplugged since boot */
        if (err != ESP_OK) {
            err = ESP_ERR_NOT_FOUND;
        }
    }
    if (err == ESP_OK) {
        err = mosaico_camera_open(cam);
    }
    if (err == ESP_OK) {
        err = mosaico_camera_start_stream(cam);
    }
    int w = 0, h = 0;
    /* A stream that never delivers a frame gets one restart (what the BSP's own
     * camera app does), then we give up. */
    for (int attempt = 0; err == ESP_OK && attempt < 2; ++attempt) {
        if (attempt > 0) {
            ESP_LOGW(TAG, "no frames from the camera, restarting the stream");
            err = mosaico_camera_restart(cam);
            if (err != ESP_OK) {
                break;
            }
        }
        err = mosaico_camera_discard_frames(cam, SETTLE_FRAMES);
        if (err == ESP_OK) {
            mosaico_camera_frame_t fr = { 0 };
            err = mosaico_camera_get_frame(cam, &fr);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "frame %" PRIu32 "x%" PRIu32, fr.width, fr.height);
                err = convert(&fr, rgb, out_size, &w, &h);
                const esp_err_t r = mosaico_camera_return_frame(cam, &fr);
                if (err == ESP_OK) {
                    err = r;
                }
            }
        }
        if (err != ESP_ERR_TIMEOUT) {
            break;
        }
        if (attempt == 0) {
            err = ESP_OK;   /* retry after the restart */
        }
    }
    if (cam) {
        mosaico_camera_stop_stream(cam);
        mosaico_camera_close(cam);
        mosaico_camera_del(cam);
    }
    mosaico_module_mgr_deinit();
    ppa_unregister_client(c.ppa);
    c.ppa = NULL;
    if (err == ESP_OK) {
        err = encode(rgb, w, h, jpeg, len);
    }
    heap_caps_free(rgb);
    xSemaphoreGive(c.lock);
    atomic_store(&wt.pause, false);
    if (wt.task) {
        xTaskNotifyGive(wt.task);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "photo %dx%d, %u bytes", w, h, (unsigned)*len);
    } else {
        ESP_LOGW(TAG, "capture failed: %s", esp_err_to_name(err));
    }
    return err;
}

/* ---- Watching: cheap motion tracking for the eyes --------------------------
 *
 * While someone may be around, stream the sensor and compare a coarse grid of
 * luma samples between frames (a few thousand reads per frame, no copies). The
 * changed cells give where movement is and how much; a quick left-right swing
 * of a big moving area is a wave. Photos pause this and take the camera.
 */
#define GRID_W        48
#define GRID_H        27
#define DIFF_MIN      16       /* luma change that counts (4-sample average) */
#define CELLS_MIN     39       /* under 3% of the grid = grain (a dark room reads 0-1%; a person 8%+) */
#define GLOBAL_PCT    45       /* more = exposure or a light switched, not a person */
#define FRAME_GAP_MS  70       /* ~8 processed frames a second */
#define WAVE_FRAMES   12       /* look-back for a wave (~1.5 s) */
#define WAVE_PCT      5        /* a frame counts toward a wave above this */
#define WAVE_SWING    30       /* centroid travel (of 200) between reversals */
#define WAVE_COOL_US  (2500LL * 1000)
#ifndef APP_CAMERA_GAZE_FLIP_X
#define APP_CAMERA_GAZE_FLIP_X 0   /* hand test 11/29: flipped, a hand on the viewer's left read as right */
#endif

static uint8_t luma_at(const uint8_t *px, uint32_t bpl, uint32_t x, uint32_t y)
{
    /* UYVY: U Y0 V Y1. Average a 2x2 block of Y samples two pixels apart. */
    const uint8_t *r0 = px + y * bpl + (x & ~1U) * 2U;
    const uint8_t *r1 = r0 + 2U * bpl;
    return (uint8_t)((r0[1] + r0[3] + r1[1] + r1[3] + 2) >> 2);
}

/* RGB565 (little-endian): green is 6 bits and carries most of the luma. */
static uint8_t luma565_at(const uint8_t *px, uint32_t bpl, uint32_t x, uint32_t y)
{
    const uint16_t *r0 = (const uint16_t *)(px + y * bpl) + x;
    const uint16_t *r1 = (const uint16_t *)(px + (y + 2U) * bpl) + x;
    const unsigned g = ((r0[0] >> 5) & 0x3F) + ((r0[2] >> 5) & 0x3F) + ((r1[0] >> 5) & 0x3F) + ((r1[2] >> 5) & 0x3F);
    return (uint8_t)(g > 252 ? 252 : g);   /* 4 x 6 bits ~ 0..252 */
}

typedef struct {
    uint8_t prev[GRID_H][GRID_W];
    uint8_t diff[GRID_H][GRID_W];
    bool have_prev;
    int8_t hist_x[WAVE_FRAMES];
    uint8_t hist_pct[WAVE_FRAMES];
    int hist_n;
    int64_t last_wave_us;
} watch_ctx_t;

static void wave_check(watch_ctx_t *k, app_camera_motion_t *m)
{
    memmove(&k->hist_x[1], &k->hist_x[0], WAVE_FRAMES - 1);
    memmove(&k->hist_pct[1], &k->hist_pct[0], WAVE_FRAMES - 1);
    k->hist_x[0] = (int8_t)(m->moving ? m->x : 0);
    k->hist_pct[0] = (uint8_t)(m->moving ? m->amount : 0);
    if (k->hist_n < WAVE_FRAMES) {
        k->hist_n++;
    }
    const int64_t now = esp_timer_get_time();
    if (k->hist_n < WAVE_FRAMES || now - k->last_wave_us < WAVE_COOL_US) {
        return;
    }
    /* Oldest to newest: count busy frames and direction reversals of the
     * centroid that each travel at least WAVE_SWING. */
    int busy = 0, reversals = 0, dir = 0, extreme = 0;
    bool have = false;
    for (int i = WAVE_FRAMES - 1; i >= 0; --i) {
        if (k->hist_pct[i] < WAVE_PCT) {
            continue;
        }
        busy++;
        const int x = k->hist_x[i];
        if (!have) {
            extreme = x;
            have = true;
        } else if (dir == 0) {               /* first swing either way */
            if (x - extreme >= WAVE_SWING || extreme - x >= WAVE_SWING) {
                dir = x > extreme ? 1 : -1;
                extreme = x;
            }
        } else if (dir > 0) {                /* moving right: follow, or turn */
            if (x > extreme) {
                extreme = x;
            } else if (extreme - x >= WAVE_SWING) {
                reversals++; dir = -1; extreme = x;
            }
        } else {
            if (x < extreme) {
                extreme = x;
            } else if (x - extreme >= WAVE_SWING) {
                reversals++; dir = 1; extreme = x;
            }
        }
    }
    if (busy >= 6 && reversals >= 2) {
        m->wave = true;
        k->last_wave_us = now;
        memset(k->hist_pct, 0, sizeof(k->hist_pct));
        ESP_LOGI(TAG, "wave (%d busy frames, %d reversals)", busy, reversals);
    }
}

static void analyze(watch_ctx_t *k, const mosaico_camera_frame_t *fr, app_camera_motion_t *m)
{
    *m = (app_camera_motion_t){ 0 };
    const uint32_t bpl = fr->bytes_per_line ? fr->bytes_per_line : fr->width * 2U;
    const uint8_t *px = fr->data;
    const uint32_t W = fr->width, H = fr->height;
    esp_cache_msync((void *)fr->data, fr->size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    /* Pass 1: per-cell change. */
    uint8_t *d8 = k->diff[0];
    for (int gy = 0; gy < GRID_H; ++gy) {
        const uint32_t y = (uint32_t)((gy * 2 + 1) * (int)(H - 4) / (GRID_H * 2));
        for (int gx = 0; gx < GRID_W; ++gx) {
            const uint32_t x = (uint32_t)((gx * 2 + 1) * (int)(W - 4) / (GRID_W * 2));
            const uint8_t v = fr->pixel_format == V4L2_PIX_FMT_RGB565 ? luma565_at(px, bpl, x, y)
                                                                     : luma_at(px, bpl, x, y);
            const int d = abs((int)v - (int)k->prev[gy][gx]);
            k->prev[gy][gx] = v;
            d8[gy * GRID_W + gx] = (uint8_t)(d >= DIFF_MIN ? (d > 255 ? 255 : d) : 0);
        }
    }
    /* Pass 2: keep changes that come in blobs. Sensor grain (a dark room) flips
     * scattered single cells; a moving person changes neighbouring ones. */
    int cells = 0;
    int64_t sx = 0, sy = 0, wsum = 0;
    for (int gy = 0; gy < GRID_H && k->have_prev; ++gy) {
        for (int gx = 0; gx < GRID_W; ++gx) {
            const int d = d8[gy * GRID_W + gx];
            if (!d) {
                continue;
            }
            const int n = (gx > 0 && d8[gy * GRID_W + gx - 1]) + (gx < GRID_W - 1 && d8[gy * GRID_W + gx + 1]) +
                          (gy > 0 && d8[(gy - 1) * GRID_W + gx]) + (gy < GRID_H - 1 && d8[(gy + 1) * GRID_W + gx]);
            if (n < 2) {
                continue;
            }
            cells++;
            sx += (int64_t)((gx * 2 + 1) * (int)(W - 4) / (GRID_W * 2)) * d;
            sy += (int64_t)((gy * 2 + 1) * (int)(H - 4) / (GRID_H * 2)) * d;
            wsum += d;
        }
    }
    if (!k->have_prev) {
        k->have_prev = true;
        return;
    }
    const int pct = cells * 100 / (GRID_W * GRID_H);
    if (cells >= CELLS_MIN && pct <= GLOBAL_PCT && wsum > 0) {
        /* Sensor (sx, sy) -> the upright photo: rotated a quarter turn clockwise,
         * then flipped top to bottom (see convert()), so photo u = H-1-sy and
         * v = W-1-sx. The photo is what's in front of the board; the viewer's
         * left is the photo's right, so screen x = -(u centred). */
        const float cx = (float)sx / (float)wsum / (float)W;   /* 0..1 */
        const float cy = (float)sy / (float)wsum / (float)H;
        int gx = (int)((2.0f * cy - 1.0f) * 100.0f);
        const int gy = (int)((1.0f - 2.0f * cx) * 100.0f);
        if (APP_CAMERA_GAZE_FLIP_X) {
            gx = -gx;
        }
        m->moving = true;
        m->x = gx < -100 ? -100 : gx > 100 ? 100 : gx;
        m->y = gy < -100 ? -100 : gy > 100 ? 100 : gy;
        m->amount = pct;
    }
    wave_check(k, m);
}

static void watch_task(void *arg)
{
    (void)arg;
    watch_ctx_t *k = heap_caps_calloc(1, sizeof(*k), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int failures = 0;
    for (;;) {
        if (!k || !atomic_load(&wt.want) || atomic_load(&wt.pause) || !c.present) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        if (xSemaphoreTake(c.lock, pdMS_TO_TICKS(500)) != pdTRUE) {
            continue;
        }
        /* Watch in the sensor's light mode (640x480 at 15 fps: about a fifth of
         * the memory traffic of the 1280x720 default, which starved audio and
         * the wake word). Fall back to the default if the sensor refuses it. */
        mosaico_camera_handle_t cam = NULL;
        esp_err_t err = ESP_FAIL;
        for (int attempt = 0; attempt < 2 && err != ESP_OK; ++attempt) {
            if (cam) {
                mosaico_camera_close(cam);
                mosaico_camera_del(cam);
                cam = NULL;
            }
            mosaico_camera_config_t cfg = MOSAICO_CAMERA_DEFAULT_CONFIG();
            cfg.slot = MOSAICO_MODULE_MGR_SLOT_LEFT;
            cfg.frame_timeout_ms = FRAME_TIMEOUT_MS;
            if (attempt == 0 && !wt.full_res) {
                cfg.width = 640;
                cfg.height = 480;
                cfg.pixel_format = V4L2_PIX_FMT_UYVY;
            }
            err = mosaico_camera_new(&cfg, &cam);
            if (err == ESP_OK) {
                err = mosaico_camera_open(cam);
            }
            if (err != ESP_OK && attempt == 0) {
                ESP_LOGW(TAG, "light watch mode refused (%s); using the default", esp_err_to_name(err));
                wt.full_res = true;
            }
        }
        if (err == ESP_OK) {
            err = mosaico_camera_start_stream(cam);
        }
        if (err == ESP_OK) {
            err = mosaico_camera_discard_frames(cam, SETTLE_FRAMES);
        }
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "watching");
            failures = 0;
        }
        k->have_prev = false;
        k->hist_n = 0;
        int timeouts = 0;
        while (err == ESP_OK && atomic_load(&wt.want) && !atomic_load(&wt.pause)) {
            mosaico_camera_frame_t fr = { 0 };
            err = mosaico_camera_get_frame(cam, &fr);
            if (err == ESP_ERR_TIMEOUT && ++timeouts <= 1) {
                err = mosaico_camera_restart(cam);
                k->have_prev = false;
                continue;
            }
            if (err != ESP_OK) {
                break;
            }
            timeouts = 0;
            app_camera_motion_t m;
            if (fr.pixel_format == V4L2_PIX_FMT_UYVY || fr.pixel_format == V4L2_PIX_FMT_RGB565) {
                analyze(k, &fr, &m);
            } else {
                m = (app_camera_motion_t){ 0 };
            }
            err = mosaico_camera_return_frame(cam, &fr);
            if (wt.cb) {
                wt.cb(&m, wt.ctx);
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(FRAME_GAP_MS));
        }
        if (cam) {
            mosaico_camera_stop_stream(cam);
            mosaico_camera_close(cam);
            mosaico_camera_del(cam);
        }
        mosaico_module_mgr_deinit();
        xSemaphoreGive(c.lock);
        if (err != ESP_OK) {
            /* Unplugged or wedged: back off (longer each time) and retry. */
            ESP_LOGW(TAG, "watching stopped: %s", esp_err_to_name(err));
            failures = failures < 6 ? failures + 1 : 6;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000 * failures));
        } else {
            ESP_LOGI(TAG, "watching paused");
        }
    }
}

esp_err_t app_camera_watch_start(app_camera_watch_cb_t cb, void *ctx)
{
    if (!c.ready || wt.task) {
        return c.ready ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    wt.cb = cb;
    wt.ctx = ctx;
    if (xTaskCreateWithCaps(watch_task, "cam_watch", 4096, NULL, 2, &wt.task, MALLOC_CAP_SPIRAM) != pdPASS) {
        wt.task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void app_camera_watch(bool on)
{
    if (atomic_exchange(&wt.want, on) != on && wt.task) {
        xTaskNotifyGive(wt.task);
    }
}

bool app_camera_watching(void)
{
    return atomic_load(&wt.want) && !atomic_load(&wt.pause) && c.present;
}
