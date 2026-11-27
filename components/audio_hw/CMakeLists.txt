# 音频硬件：ICS-43434 麦克风（I2S0 RX）+ MAX98357A 功放（I2S1 TX），见 include/audio_hw.h
idf_component_register(SRCS "audio_hw_discrete.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2s
                       PRIV_REQUIRES board protocol)
