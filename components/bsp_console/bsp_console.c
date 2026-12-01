#include "bsp_console.h"

#include <stdint.h>
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "freertos/FreeRTOS.h"

esp_err_t bsp_console_init(void)
{
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t ret = usb_serial_jtag_driver_install(&config);
    if (ret == ESP_OK) usb_serial_jtag_vfs_use_driver();
    return ret;
}

size_t bsp_console_read_line(char *line, size_t max)
{
    size_t len = 0;
    for (;;) {
        uint8_t ch;
        if (usb_serial_jtag_read_bytes(&ch, 1, portMAX_DELAY) != 1) continue;
        if (ch == '\r' || ch == '\n') {
            line[len] = '\0';
            return len;
        }
        if (len + 1 < max) line[len++] = (char)ch;
    }
}
