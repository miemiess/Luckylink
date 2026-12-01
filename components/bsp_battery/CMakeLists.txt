# 电池电压采样驱动（ADC oneshot + 曲线校准 + 截尾平均 + 分压换算）。通道由调用者传入
idf_component_register(SRCS "bsp_battery.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_adc)
