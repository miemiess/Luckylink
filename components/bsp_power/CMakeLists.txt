# 电源管理：深度睡眠（EXT1 引脚唤醒）、唤醒原因、重启、Flash 容量
idf_component_register(SRCS "bsp_power.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_gpio esp_hw_support spi_flash)
