idf_component_register(SRCS "main.c" "dashboard.c" "debug_console.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES app_controller board buttons nvs_flash spi_flash
                                     esp_driver_uart)
