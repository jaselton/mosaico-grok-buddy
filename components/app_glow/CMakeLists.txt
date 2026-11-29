idf_component_register(SRCS "app_glow.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common app_buddy
    PRIV_REQUIRES app_alarm esp-mosaico-bsp esp_timer log freertos)
