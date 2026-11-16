idf_component_register(SRCS "board.c" "lcd.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c
                       PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_lcd)
