// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Phone Wi-Fi setup over Bluetooth LE, using Espressif's provisioning protocol
 * (the "ESP BLE Provisioning" app on iOS and Android). Bluetooth only runs
 * while setup is open, so it costs no memory the rest of the time. The session
 * is encrypted (security 1) and needs a 6-digit code shown on the screen.
 */

typedef enum {
    APP_BLE_OFF = 0,
    APP_BLE_WAITING,      /* advertising, waiting for the phone */
    APP_BLE_CONNECTED,    /* phone connected */
    APP_BLE_JOINING,      /* got a network from the phone, joining it */
    APP_BLE_DONE,         /* joined */
    APP_BLE_FAILED,       /* wrong password or network not found */
    APP_BLE_NO_MEMORY,    /* Bluetooth could not start */
} app_ble_state_t;

typedef struct {
    /** A network arrived from the phone (event task): save and join it. */
    void (*on_wifi)(const char *ssid, const char *password, void *ctx);
    void *ctx;
} app_ble_config_t;

esp_err_t app_ble_init(const app_ble_config_t *config);
/** Start advertising for up to five minutes with a fresh code. Any task. */
esp_err_t app_ble_setup_start(void);
/** Stop and free Bluetooth. Any task. */
void app_ble_setup_stop(void);
app_ble_state_t app_ble_state(void);
/** Name the phone sees ("PROV_BUDDY_XXXX") and the 6-digit code. */
const char *app_ble_name(void);
const char *app_ble_code(void);

#ifdef __cplusplus
}
#endif
