// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Room sensing from the Interaction module (either slot): the ambient light
 * level for auto-brightness and the PIR for "someone's here". Polls on its own
 * task; readers just load the latest values. The LEDs belong to app_glow.
 */

/** Find the module and start polling. ESP_ERR_NOT_FOUND without the module. */
esp_err_t app_sense_start(void);
bool app_sense_present(void);
/** The module's slot (bsp_subboard_slot_t), or -1. */
int app_sense_slot(void);
/** Smoothed room light, 0 (dark) .. 100 (bright); -1 without the module. */
int app_sense_light(void);
/** esp_timer time of the last PIR trigger, 0 if never. */
int64_t app_sense_last_motion_us(void);

#ifdef __cplusplus
}
#endif
