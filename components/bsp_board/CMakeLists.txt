# 板级入口：LuckyLink 产品 PCB 的引脚表（include/bsp_board_config.h）和装配（bsp_board.c）。
# 驱动来自 ESP32S3_Luca_BSP 库，版本锁定在 idf_component.yml；这里公开依赖它们，
# 业务代码只需 PRIV_REQUIRES bsp_board 就能 include 全部驱动头文件
idf_component_register(SRCS "bsp_board.c"
                       INCLUDE_DIRS "include"
                       REQUIRES bsp_common bsp_ota esp32s3_key esp32s3_led esp32s3_adc_battery
                                esp32s3_power esp32s3_storage esp32s3_console ws2812 ics43434
                                max98357a)
