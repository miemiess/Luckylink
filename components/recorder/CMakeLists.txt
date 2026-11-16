idf_component_register(SRCS "recorder.c"
                       INCLUDE_DIRS "include"
                       REQUIRES protocol
                       PRIV_REQUIRES audio_hw board clip_store esp_driver_i2s esp_timer)
