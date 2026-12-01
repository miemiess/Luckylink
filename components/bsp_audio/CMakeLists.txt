# 音频驱动：I2S 数字麦克风（RX）、I2S 功放（TX）+ PCM 处理函数。引脚由调用者传入
idf_component_register(SRCS "bsp_i2s_mic.c" "bsp_i2s_spk.c" "bsp_pcm.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_i2s)
