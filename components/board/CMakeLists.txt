# 板级组件：按 Kconfig 的 LUCKYLINK_BOARD 选择开发板或产品板的实现，
# 对外接口相同（include/board.h、include/board_config.h）
if(CONFIG_LUCKYLINK_BOARD_PRODUCT)
    set(srcs "board_product.c")
else()
    set(srcs "board_devboard.c" "lcd.c")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c
                       PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_rmt
                                     esp_hw_support esp_lcd)
