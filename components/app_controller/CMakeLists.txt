idf_component_register(SRCS "app_controller.c"
                       INCLUDE_DIRS "include"
                       REQUIRES battery ble_service clip_store protocol
                       PRIV_REQUIRES audio_hw audio_transfer board buttons event_store inbox_store
                                     indicators player recorder rx_transfer nvs_flash esp_timer)
