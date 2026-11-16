idf_component_register(SRCS "ble_service.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES board protocol bt nvs_flash esp_timer)
