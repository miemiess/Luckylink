# GPIO 按键驱动：多键电平读取 + 通用去抖器。引脚由调用者传入
idf_component_register(SRCS "bsp_key.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_gpio)
