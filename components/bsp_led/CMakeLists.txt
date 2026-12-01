# GPIO 指示灯驱动（单色 LED，高/低有效可配）。引脚由调用者传入
idf_component_register(SRCS "bsp_led.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_gpio)
