# USB Serial/JTAG 控制台：安装驱动（日志也改走驱动）、按行读取输入
idf_component_register(SRCS "bsp_console.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_usb_serial_jtag)
