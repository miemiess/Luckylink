# 板级支持包总入口：产品 PCB 的引脚表（include/bsp_board_config.h）和驱动装配。
# 公开依赖全部 BSP 驱动，业务代码只需 REQUIRES bsp_board
idf_component_register(SRCS "bsp_board.c"
                       INCLUDE_DIRS "include"
                       REQUIRES bsp_common bsp_key bsp_led bsp_ws2812 bsp_audio bsp_battery
                                bsp_power bsp_storage bsp_console)
