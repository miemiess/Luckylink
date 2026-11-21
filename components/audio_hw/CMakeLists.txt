# 按板级配置选择音频硬件实现（见 include/audio_hw.h）
if(CONFIG_LUCKYLINK_BOARD_PRODUCT)
    set(srcs "audio_hw_discrete.c")
else()
    set(srcs "audio_hw_es8388.c")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2s
                       PRIV_REQUIRES board protocol esp_driver_i2c)
