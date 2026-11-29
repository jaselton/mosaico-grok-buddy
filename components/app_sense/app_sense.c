// SPDX-License-Identifier: Apache-2.0
/*
 * Interaction module sensors without the full driver: find the module's slot
 * once with the module manager (then stop it, as the camera probe does), and
 * read just the light sensor (ADC) and the PIR (GPIO) every 200 ms (the LEDs
 * are app_glow's). The full
 * mosaico_module_interact driver keeps the manager's tasks and the touch-pad
 * state machine running, about 14 KB of internal RAM the display needs.
 */
#include "app_sense.h"

#include <stdatomic.h>

#include "bsp/subboard.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "mosaico_module_mgr.h"
#include "soc/soc_caps.h"

static const char *TAG = "app_sense";

/* Nominal S31 single-ended ADC endpoints, as in mosaico_module_interact. */
#define LDR_ZERO_CODE 2196
#define LDR_HIGH_CODE 4393
#if SOC_ADC_ATTEN_NUM <= 1
#define LDR_ATTEN ADC_ATTEN_DB_0       /* the S31 has a single attenuation */
#else
#define LDR_ATTEN ADC_ATTEN_DB_12
#endif

static struct {
    bool present;
    int slot;
    gpio_num_t pir, ldr;
    adc_oneshot_unit_handle_t adc;
    adc_channel_t ch;
    bool inverted;
    atomic_int light;          /* x10 fixed point of the smoothed level */
    atomic_llong motion_us;
} s = { .light = -10 };

/* Which slot holds the Interaction module, or -1. */
static int find_slot(void)
{
    if (mosaico_module_mgr_init(NULL) != ESP_OK) {
        return -1;
    }
    int slot = -1;
    for (int i = 0; i < 25 && slot < 0; ++i) {   /* debounce + descriptor read take ~1 s */
        bool settled = true;
        for (int k = MOSAICO_MODULE_MGR_SLOT_LEFT; k <= MOSAICO_MODULE_MGR_SLOT_RIGHT; ++k) {
            mosaico_module_mgr_info_t info;
            if (mosaico_module_mgr_get_info((mosaico_module_mgr_slot_t)k, &info) != ESP_OK) {
                settled = false;
                continue;
            }
            if (info.presence == MOSAICO_MODULE_PRESENCE_PRESENT &&
                    info.descriptor_state == MOSAICO_MODULE_DESCRIPTOR_VALID) {
                if (info.eeprom.board_type == MOSAICO_BOARD_TYPE_INTERACT) {
                    slot = k;
                }
            } else if (info.presence != MOSAICO_MODULE_PRESENCE_ABSENT) {
                settled = false;
            }
        }
        if (settled && slot < 0 && i > 8) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    mosaico_module_mgr_deinit();
    return slot;
}

static int read_level(void)
{
    int raw = 0;
    if (adc_oneshot_read(s.adc, s.ch, &raw) != ESP_OK) {
        return -1;
    }
    /* Even channels are N-side inputs: their codes fall as the voltage rises. */
    int level = s.inverted ? LDR_ZERO_CODE - raw : raw - LDR_ZERO_CODE;
    const int span = s.inverted ? LDR_ZERO_CODE : LDR_HIGH_CODE - LDR_ZERO_CODE;
    level = level < 0 ? 0 : level > span ? span : level;
    return level * 100 / span;
}

static void sense_task(void *arg)
{
    (void)arg;
    float smooth = -1;
    bool was_motion = false;
    int64_t last_log = 0;
    for (;;) {
        const int l = read_level();
        if (l >= 0) {
            /* Smooth so a hand passing the sensor doesn't flicker the screen. */
            smooth = smooth < 0 ? l : smooth * 0.9f + l * 0.1f;
            atomic_store(&s.light, (int)(smooth * 10));
        }
        const bool motion = gpio_get_level(s.pir) != 0;
        if (motion) {
            atomic_store(&s.motion_us, esp_timer_get_time());
            if (!was_motion) {
                ESP_LOGI(TAG, "motion");
            }
        }
        was_motion = motion;
        if (esp_timer_get_time() - last_log > 60LL * 1000 * 1000) {
            last_log = esp_timer_get_time();
            ESP_LOGI(TAG, "light %d", (int)smooth);
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

esp_err_t app_sense_start(void)
{
    const int slot = find_slot();
    if (slot < 0) {
        ESP_LOGW(TAG, "no interaction module");
        return ESP_ERR_NOT_FOUND;
    }
    s.pir = bsp_subboard_map_gpio((bsp_subboard_slot_t)slot, GPIO_NUM_4);
    s.ldr = bsp_subboard_map_gpio((bsp_subboard_slot_t)slot, GPIO_NUM_53);
    const gpio_config_t pir = {
        .pin_bit_mask = BIT64(s.pir),
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    const char *step = "PIR GPIO";
    esp_err_t err = gpio_config(&pir);
    adc_unit_t unit = ADC_UNIT_1;
    if (err == ESP_OK) {
        step = "light ADC channel";
        err = adc_oneshot_io_to_channel(s.ldr, &unit, &s.ch);
    }
    if (err == ESP_OK) {
        step = "ADC unit";
        const adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = unit };
        err = adc_oneshot_new_unit(&ucfg, &s.adc);
    }
    if (err == ESP_OK) {
        step = "ADC config";
        const adc_oneshot_chan_cfg_t ccfg = { .bitwidth = ADC_BITWIDTH_DEFAULT, .atten = LDR_ATTEN };
        err = adc_oneshot_config_channel(s.adc, s.ch, &ccfg);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "interaction module sensors: %s failed (%s)", step, esp_err_to_name(err));
        return err;
    }
    s.inverted = (s.ch & 1U) == 0;
    if (xTaskCreateWithCaps(sense_task, "sense", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s.slot = slot;
    s.present = true;
    ESP_LOGI(TAG, "interaction module (%s slot): light GPIO%d, motion GPIO%d", slot ? "right" : "left", s.ldr, s.pir);
    return ESP_OK;
}

bool app_sense_present(void)
{
    return s.present;
}

int app_sense_light(void)
{
    const int v = atomic_load(&s.light);
    return v < 0 ? -1 : v / 10;
}

int64_t app_sense_last_motion_us(void)
{
    return atomic_load(&s.motion_us);
}

int app_sense_slot(void)
{
    return s.present ? s.slot : -1;
}
