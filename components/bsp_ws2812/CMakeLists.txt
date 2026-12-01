# WS2812 RGB 灯驱动（RMT）+ 颜色工具函数（色环、呼吸）。引脚由调用者传入
idf_component_register(SRCS "bsp_ws2812.c" "bsp_color.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_rmt)
