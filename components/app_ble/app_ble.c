// SPDX-License-Identifier: Apache-2.0
/*
 * Phone Wi-Fi setup over BLE (Espressif network_provisioning, BLE scheme,
 * security 2: SRP6a with username "wifiprov" and a fresh 6-digit code shown on
 * screen as the password). Started on
 * demand and torn down afterwards, including the Bluetooth controller, so the
 * stack only holds memory while setup is open.
 */
#include "app_ble.h"

#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_srp.h"
#include "esp_timer.h"
#include "network_provisioning/manager.h"
#include "network_provisioning/scheme_ble.h"

static const char *TAG = "app_ble";

#define SETUP_TIMEOUT_US (5LL * 60 * 1000 * 1000)

static struct {
    app_ble_config_t cfg;
    atomic_int state;
    bool running;
    char name[24];
    char code[8];
    esp_timer_handle_t timeout;
    esp_timer_handle_t teardown;
    char *salt, *verifier;
    network_prov_security2_params_t sec2;
} b;

#define SEC2_USER "wifiprov"   /* the Espressif app's default username */

static void log_heap(const char *when)
{
    ESP_LOGI(TAG, "%s: internal free %u, largest DMA block %u", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
}

/* Deinit can't run inside the manager's own event callback: defer it. */
static void teardown_cb(void *arg)
{
    (void)arg;
    if (!b.running) {
        return;
    }
    b.running = false;
    esp_timer_stop(b.timeout);
    network_prov_mgr_deinit();
    free(b.salt);
    free(b.verifier);
    b.salt = b.verifier = NULL;
    log_heap("bluetooth off");
    const int s = atomic_load(&b.state);
    if (s != APP_BLE_DONE && s != APP_BLE_FAILED && s != APP_BLE_NO_MEMORY) {
        atomic_store(&b.state, APP_BLE_OFF);
    }
}

static void timeout_cb(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "setup timed out");
    network_prov_mgr_stop_provisioning();
    esp_timer_start_once(b.teardown, 200 * 1000);
}

static void on_prov(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == PROTOCOMM_TRANSPORT_BLE_EVENT) {
        if (id == PROTOCOMM_TRANSPORT_BLE_CONNECTED) {
            ESP_LOGI(TAG, "phone connected");
            atomic_store(&b.state, APP_BLE_CONNECTED);
        } else if (id == PROTOCOMM_TRANSPORT_BLE_DISCONNECTED && atomic_load(&b.state) == APP_BLE_CONNECTED) {
            atomic_store(&b.state, APP_BLE_WAITING);
        }
        return;
    }
    switch (id) {
    case NETWORK_PROV_WIFI_CRED_RECV: {
        const wifi_sta_config_t *w = data;
        char ssid[33] = "", pass[65] = "";
        memcpy(ssid, w->ssid, 32);
        memcpy(pass, w->password, 64);
        ESP_LOGI(TAG, "got a network from the phone");
        atomic_store(&b.state, APP_BLE_JOINING);
        if (b.cfg.on_wifi) {
            b.cfg.on_wifi(ssid, pass, b.cfg.ctx);
        }
        memset(pass, 0, sizeof(pass));
        break;
    }
    case NETWORK_PROV_WIFI_CRED_SUCCESS:
        ESP_LOGI(TAG, "phone setup joined the network");
        atomic_store(&b.state, APP_BLE_DONE);
        break;
    case NETWORK_PROV_WIFI_CRED_FAIL:
        ESP_LOGW(TAG, "phone setup: could not join");
        atomic_store(&b.state, APP_BLE_FAILED);
        break;
    case NETWORK_PROV_END:
        esp_timer_start_once(b.teardown, 200 * 1000);
        break;
    default:
        break;
    }
}

esp_err_t app_ble_init(const app_ble_config_t *config)
{
    if (config) {
        b.cfg = *config;
    }
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    /* "PROV_" is what the Espressif app lists by default. */
    snprintf(b.name, sizeof(b.name), "PROV_BUDDY_%02X%02X", mac[4], mac[5]);
    const esp_timer_create_args_t t1 = { .callback = timeout_cb, .name = "ble_timeout" };
    const esp_timer_create_args_t t2 = { .callback = teardown_cb, .name = "ble_teardown" };
    ESP_ERROR_CHECK(esp_timer_create(&t1, &b.timeout));
    ESP_ERROR_CHECK(esp_timer_create(&t2, &b.teardown));
    ESP_ERROR_CHECK(esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, on_prov, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(PROTOCOMM_TRANSPORT_BLE_EVENT, ESP_EVENT_ANY_ID, on_prov, NULL));
    return ESP_OK;
}

esp_err_t app_ble_setup_start(void)
{
    if (b.running) {
        return ESP_OK;
    }
    log_heap("before bluetooth");
    snprintf(b.code, sizeof(b.code), "%06u", (unsigned)(esp_random() % 1000000));
    /* The code is the SRP password; only its salt and verifier stay on the device. */
    int vlen = 0;
    free(b.salt);
    free(b.verifier);
    b.salt = b.verifier = NULL;
    esp_err_t err = esp_srp_gen_salt_verifier(SEC2_USER, strlen(SEC2_USER), b.code, strlen(b.code), &b.salt, 16,
                                              &b.verifier, &vlen);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SRP setup failed: %s", esp_err_to_name(err));
        atomic_store(&b.state, APP_BLE_NO_MEMORY);
        return err;
    }
    b.sec2 = (network_prov_security2_params_t){ .salt = b.salt, .salt_len = 16, .verifier = b.verifier,
                                                .verifier_len = (uint16_t)vlen };
    network_prov_mgr_config_t cfg = {
        .scheme = network_prov_scheme_ble,
        .scheme_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE,   /* keep BT memory so setup can run again */
        .app_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE,
    };
    err = network_prov_mgr_init(cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "provisioning init failed: %s", esp_err_to_name(err));
        atomic_store(&b.state, APP_BLE_NO_MEMORY);
        return err;
    }
    b.running = true;
    err = network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_2, &b.sec2, b.name, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bluetooth start failed: %s", esp_err_to_name(err));
        network_prov_mgr_deinit();
        b.running = false;
        atomic_store(&b.state, APP_BLE_NO_MEMORY);
        return err;
    }
    atomic_store(&b.state, APP_BLE_WAITING);
    esp_timer_start_once(b.timeout, SETUP_TIMEOUT_US);
    log_heap("bluetooth on");
    ESP_LOGI(TAG, "advertising as %s", b.name);
    return ESP_OK;
}

void app_ble_setup_stop(void)
{
    if (!b.running) {
        atomic_store(&b.state, APP_BLE_OFF);
        return;
    }
    network_prov_mgr_stop_provisioning();
    esp_timer_start_once(b.teardown, 200 * 1000);
    atomic_store(&b.state, APP_BLE_OFF);
}

app_ble_state_t app_ble_state(void)
{
    return (app_ble_state_t)atomic_load(&b.state);
}

const char *app_ble_name(void)
{
    return b.name;
}

const char *app_ble_code(void)
{
    return b.code;
}

#else /* !CONFIG_BT_NIMBLE_ENABLED */

/* Bluetooth is off in this build: its controller holds ~35 KB of internal RAM
 * from boot, which leaves Wi-Fi unable to start. Setup reports that instead. */
esp_err_t app_ble_init(const app_ble_config_t *config)
{
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t app_ble_setup_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

void app_ble_setup_stop(void)
{
}

app_ble_state_t app_ble_state(void)
{
    return APP_BLE_NO_MEMORY;
}

const char *app_ble_name(void)
{
    return "Bluetooth off";
}

const char *app_ble_code(void)
{
    return "";
}

#endif
