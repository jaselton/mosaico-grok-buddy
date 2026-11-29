// SPDX-License-Identifier: Apache-2.0
#pragma once
/*
 * Optional camera module (left expansion slot). Everything works without it:
 * app_camera_present() is false and captures fail cleanly. The camera is only
 * powered and streaming for the duration of one capture.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start slot discovery (cheap; no camera streaming). Safe to call once at boot. */
esp_err_t app_camera_init(void);

/** True when a camera module is plugged into the left slot. */
bool app_camera_present(void);

/** Take one photo and return it as a JPEG (about 480x640, upright). The caller
 * frees *jpeg with heap_caps_free(). Blocks ~1 s. ESP_ERR_NOT_FOUND = no camera. */
esp_err_t app_camera_capture_jpeg(uint8_t **jpeg, size_t *len);

/** One analysed frame while watching. x/y: centre of the movement as the
 * viewer sees the screen (-100 left/top .. 100 right/bottom). */
typedef struct {
    bool moving;     /* enough of the picture changed */
    int x, y;
    int amount;      /* % of the picture that changed */
    bool wave;       /* a hand wave just finished */
} app_camera_motion_t;
typedef void (*app_camera_watch_cb_t)(const app_camera_motion_t *m, void *ctx);

/** Create the (idle) watcher; cb runs on its task for every analysed frame. */
esp_err_t app_camera_watch_start(app_camera_watch_cb_t cb, void *ctx);
/** Stream and analyse (~8 frames a second) while on; photos pause it. Any task. */
void app_camera_watch(bool on);
bool app_camera_watching(void);

#ifdef __cplusplus
}
#endif
