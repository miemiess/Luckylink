idf_component_register(SRCS "audio_hw.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2s
                       PRIV_REQUIRES board protocol esp_driver_i2c)
