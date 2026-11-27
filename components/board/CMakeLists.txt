# 板级组件：产品 PCB 的按键、录音灯、WS2812 和深度睡眠（include/board.h、include/board_config.h）
idf_component_register(SRCS "board_product.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_gpio esp_driver_rmt esp_hw_support)
