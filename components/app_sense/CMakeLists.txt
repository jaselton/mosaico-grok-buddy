idf_component_register(SRCS "app_sense.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES mosaico_module_mgr esp-mosaico-bsp esp_adc esp_driver_gpio esp_timer log freertos)
