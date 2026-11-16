idf_component_register(SRCS "audio_transfer.c"
                       INCLUDE_DIRS "include"
                       REQUIRES clip_store protocol
                       PRIV_REQUIRES ble_service esp_timer)
