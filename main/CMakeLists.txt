idf_component_register(SRCS "main.c" "debug_console.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES app_controller board buttons indicators nvs_flash spi_flash
                                     esp_driver_usb_serial_jtag)
