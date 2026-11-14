file(GLOB_RECURSE srcs "main.c" "src/*.c")

idf_component_register(SRCS "${srcs}"
                       PRIV_REQUIRES bt nvs_flash esp_driver_gpio esp_driver_spi esp_driver_i2c esp_lcd
                       INCLUDE_DIRS "./include")
