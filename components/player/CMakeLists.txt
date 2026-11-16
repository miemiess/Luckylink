idf_component_register(SRCS "player.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES audio_hw inbox_store protocol esp_driver_i2s)
