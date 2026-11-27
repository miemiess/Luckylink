# 有屏幕的板子才编译 LCD 演示界面（见 components/board/include/board_config.h）
set(srcs "main.c" "debug_console.c")
if(NOT CONFIG_LUCKYLINK_BOARD_PRODUCT)
    list(APPEND srcs "dashboard.c")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES app_controller board buttons nvs_flash spi_flash
                                     esp_driver_uart esp_driver_usb_serial_jtag)
