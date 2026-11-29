// SPDX-License-Identifier: Apache-2.0
#include "app_glow.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "app_alarm.h"
#include "bsp/subboard.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "soc/soc_caps.h"

static const char *TAG = "app_glow";

#define LED_COUNT     6
#define FRAME_MS      33
#define SUNRISE_S     600      /* fade in over the last ten minutes before an alarm */
#define MAX_BRIGHT    0.35f    /* of full scale: these sit right next to the screen */

typedef struct {
    float r, g, b;   /* 0..1 */
} rgb_t;

static struct {
    led_strip_handle_t strip;
    app_buddy_handle_t buddy;
    atomic_uint flash_rgb;
    atomic_llong flash_start_us, flash_end_us;
    atomic_int light;
    atomic_bool night, off;
    uint8_t shown[LED_COUNT][3];
} g = { .light = -1 };

static float breathe(int64_t t_ms, int period_ms)
{
    return 0.5f - 0.5f * cosf((float)(t_ms % period_ms) / (float)period_ms * 6.2831853f);
}

static void fill(rgb_t *px, float r, float gg, float b)
{
    for (int i = 0; i < LED_COUNT; ++i) {
        px[i] = (rgb_t){ r, gg, b };
    }
}

/* Returns true when the pattern must stay bright at night (alarm, sunrise). */
static bool compose(rgb_t *px, int64_t t_ms)
{
    fill(px, 0, 0, 0);
    if (atomic_load(&g.off)) {
        return false;
    }
    const int64_t now_us = esp_timer_get_time();
    const int64_t fs = atomic_load(&g.flash_start_us), fe = atomic_load(&g.flash_end_us);
    if (now_us < fe && fe > fs) {
        const unsigned c = atomic_load(&g.flash_rgb);
        const float k = 1.0f - (float)(now_us - fs) / (float)(fe - fs);
        fill(px, (c >> 16 & 0xFF) / 255.0f * k, (c >> 8 & 0xFF) / 255.0f * k, (c & 0xFF) / 255.0f * k);
        return false;
    }
    if (app_alarm_ringing()) {
        /* Alternate halves, fast. */
        const bool a = (t_ms / 250) % 2;
        for (int i = 0; i < LED_COUNT; ++i) {
            px[i] = ((i < LED_COUNT / 2) == a) ? (rgb_t){ 1.0f, 0.12f, 0.0f } : (rgb_t){ 0.25f, 0.0f, 0.0f };
        }
        return true;
    }
    switch (app_buddy_live_state(g.buddy)) {
    case APP_BUDDY_LISTENING: {
        const float k = 0.25f + 0.75f * breathe(t_ms, 1800);
        fill(px, 0.05f * k, 0.25f * k, 1.0f * k);
        return false;
    }
    case APP_BUDDY_THINKING: {
        /* A soft amber dot running round with a tail. */
        const float pos = (float)(t_ms % 900) / 900.0f * LED_COUNT;
        for (int i = 0; i < LED_COUNT; ++i) {
            float d = pos - (float)i;
            if (d < 0) {
                d += LED_COUNT;
            }
            const float k = d < 3.0f ? 1.0f - d / 3.0f : 0.0f;
            px[i] = (rgb_t){ 1.0f * k, 0.45f * k, 0.0f };
        }
        return false;
    }
    case APP_BUDDY_SPEAKING: {
        const float lv = (float)app_buddy_live_level(g.buddy) / 255.0f;
        const float k = 0.15f + 0.85f * (lv > 1.0f ? 1.0f : lv);
        fill(px, 0.10f * k, 0.85f * k, 1.0f * k);
        return false;
    }
    default:
        break;
    }
    app_alarm_timer_t tm;
    if (app_alarm_timer_get(&tm) && tm.running && tm.total_s > 0) {
        /* Gauge: lit LEDs = time left; the last one breathes. */
        const float left = (float)tm.remaining_ms / (1000.0f * (float)tm.total_s) * LED_COUNT;
        for (int i = 0; i < LED_COUNT; ++i) {
            float k = left - (float)i;
            k = k >= 1.0f ? 0.35f : k > 0 ? 0.35f * (0.4f + 0.6f * breathe(t_ms, 1400)) : 0.0f;
            px[i] = (rgb_t){ 0.1f * k, 1.0f * k, 0.35f * k };
        }
        return false;
    }
    const int to_alarm = app_alarm_seconds_to_next();
    if (to_alarm >= 0 && to_alarm <= SUNRISE_S) {
        /* Sunrise: deep red to warm white. */
        const float k = 1.0f - (float)to_alarm / SUNRISE_S;
        fill(px, 0.15f + 0.85f * k, 0.02f + 0.55f * k * k, 0.15f * k * k * k);
        for (int i = 0; i < LED_COUNT; ++i) {
            px[i].r *= k; px[i].g *= k; px[i].b *= k;
        }
        return true;
    }
    return false;
}

static void glow_task(void *arg)
{
    (void)arg;
    rgb_t px[LED_COUNT];
    for (;;) {
        const int64_t t_ms = esp_timer_get_time() / 1000;
        const bool wake = compose(px, t_ms);
        /* Brightness follows the room (dim in a dark room, never blinding). */
        const int light = atomic_load(&g.light);
        float scale = MAX_BRIGHT * (light < 0 ? 0.6f : 0.15f + 0.85f * (float)light / 100.0f);
        if (atomic_load(&g.night) && !wake) {
            scale *= 0.2f;
        }
        bool changed = false;
        uint8_t out[LED_COUNT][3];
        for (int i = 0; i < LED_COUNT; ++i) {
            const float v[3] = { px[i].r, px[i].g, px[i].b };
            for (int k = 0; k < 3; ++k) {
                float f = v[k] * scale;
                f = f < 0 ? 0 : f > 1 ? 1 : f;
                out[i][k] = (uint8_t)(f * f * 255.0f + 0.5f);   /* rough gamma */
                changed |= out[i][k] != g.shown[i][k];
            }
        }
        if (changed) {
            for (int i = 0; i < LED_COUNT; ++i) {
                led_strip_set_pixel(g.strip, i, out[i][0], out[i][1], out[i][2]);
            }
            if (led_strip_refresh(g.strip) == ESP_OK) {
                memcpy(g.shown, out, sizeof(out));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(FRAME_MS));
    }
}

esp_err_t app_glow_start(int slot, app_buddy_handle_t buddy)
{
    if (g.strip) {
        return ESP_OK;
    }
    if (slot < 0 || !buddy) {
        return ESP_ERR_INVALID_ARG;
    }
    g.buddy = buddy;
    const led_strip_config_t sc = {
        .strip_gpio_num = bsp_subboard_map_gpio((bsp_subboard_slot_t)slot, GPIO_NUM_15),
        .max_leds = LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    /* One memory block, no DMA (as the module driver does: the RMT pool is small). */
    const led_strip_rmt_config_t rc = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL,
    };
    esp_err_t err = led_strip_new_rmt_device(&sc, &rc, &g.strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LEDs unavailable: %s", esp_err_to_name(err));
        g.strip = NULL;
        return err;
    }
    led_strip_clear(g.strip);
    if (xTaskCreateWithCaps(glow_task, "glow", 3072, NULL, 2, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "mood light on GPIO%d", sc.strip_gpio_num);
    return ESP_OK;
}

void app_glow_flash(uint8_t r, uint8_t gg, uint8_t b, int ms)
{
    const int64_t now = esp_timer_get_time();
    atomic_store(&g.flash_rgb, (unsigned)r << 16 | (unsigned)gg << 8 | b);
    atomic_store(&g.flash_start_us, now);
    atomic_store(&g.flash_end_us, now + (int64_t)ms * 1000);
}

void app_glow_set_ambient(int light, bool night)
{
    atomic_store(&g.light, light);
    atomic_store(&g.night, night);
}

void app_glow_set_off(bool off)
{
    atomic_store(&g.off, off);
}
