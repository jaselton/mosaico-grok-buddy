idf_component_register(SRCS "app_ble.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES bt protocomm esp_wifi esp_event nvs_flash esp_timer)
