# BSP 通用功能函数：时间、CRC32、常用宏。与具体硬件无关，可直接复用到其他工程
idf_component_register(SRCS "bsp_time.c" "bsp_crc32.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_timer)
