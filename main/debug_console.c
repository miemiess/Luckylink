#include "debug_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_controller.h"
#include "board.h"
#include "board_config.h"
#include "buttons.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "indicators.h"
#include "freertos/task.h"
#include "sdkconfig.h"

/* 命令从主控制台读：Type-C 原生 USB（USB Serial/JTAG） */
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#define CONSOLE_LINE_MAX        48

static const char *TAG = "console";

static void click(uint8_t mask, uint32_t hold_ms)
{
    buttons_inject(mask, true);
    vTaskDelay(pdMS_TO_TICKS(hold_ms));
    buttons_inject(mask, false);
}

static void print_status(void)
{
    app_snapshot_t s;
    app_controller_get_snapshot(&s);
    ESP_LOGI(TAG,
             "state=%d ready=%d connected=%d authorized=%d owner=%d mtu=%u pairing=%us "
             "bat=%umV level=%d hello=%lu clip=%d id=%lu size=%lu acked=%lu "
             "inbox=%u unplayed=%u play=%d playing=%lu rx=%lu %lu/%lu msg='%s'",
             s.state, s.ready, s.link.connected, s.link.authorized, s.link.has_owner,
             s.link.mtu, s.link.pairing_remaining_s, s.battery.mv, s.battery.level,
             (unsigned long)s.hello_pending, s.has_clip, (unsigned long)s.clip.id,
             (unsigned long)s.clip.size, (unsigned long)s.upload_acked, s.inbox_count,
             s.inbox_unplayed, s.play_enabled, (unsigned long)s.playing_msg,
             (unsigned long)s.rx_msg, (unsigned long)s.rx_received, (unsigned long)s.rx_size,
             s.message);
}

static void run_command(char *line)
{
    if (strcmp(line, "hello") == 0) {
        click(BOARD_BTN_HELLO, 100);
    } else if (strncmp(line, "rec ", 4) == 0) {
        /* 长按：按住时长 = 600 ms 长按阈值 + 录音时长 */
        const long ms = strtol(line + 4, NULL, 10);
        if (ms > 0 && ms <= 60000) click(BOARD_BTN_VOICE, BOARD_BTN_LONG_PRESS_MS + (uint32_t)ms);
    } else if (strcmp(line, "short") == 0) {
        click(BOARD_BTN_VOICE, 100);
    } else if (strncmp(line, "tone", 4) == 0) {
        const long ms = line[4] == ' ' ? strtol(line + 5, NULL, 10) : 2000;
        app_controller_debug_add_tone(ms > 0 ? (uint32_t)ms : 2000);
    } else if (strncmp(line, "fh ", 3) == 0) {
        /* 家人问候计时快进，例如 fh 300 进入暂停期，fh 43200 触发 12 小时超时 */
        const long s = strtol(line + 3, NULL, 10);
        if (s > 0) app_controller_debug_advance_family_hello((uint32_t)s);
    } else if (strcmp(line, "inbox") == 0) {
        app_controller_debug_list_inbox();
    } else if (strcmp(line, "press") == 0) {
        buttons_inject(BOARD_BTN_VOICE, true);
    } else if (strcmp(line, "release") == 0) {
        buttons_inject(BOARD_BTN_VOICE, false);
    } else if (strcmp(line, "factory") == 0) {
        /* 两个键同时按住 8 秒：恢复出厂后进入睡眠 */
        buttons_inject(BOARD_BTN_HELLO | BOARD_BTN_VOICE, true);
        vTaskDelay(pdMS_TO_TICKS(BOARD_BTN_FACTORY_RESET_MS + 500));
        buttons_inject(BOARD_BTN_HELLO | BOARD_BTN_VOICE, false);
    } else if (strcmp(line, "status") == 0) {
        print_status();
    } else if (strcmp(line, "rainbow off") == 0) {
        indicators_set_rainbow(false, 0);
    } else if (strncmp(line, "rainbow", 7) == 0) {
        /* rainbow [一圈毫秒数]：RGB 灯彩虹色循环，与 APP 的 RGB_TEST 命令相同 */
        const long ms = line[7] == ' ' ? strtol(line + 8, NULL, 10) : 0;
        indicators_set_rainbow(true, ms > 0 ? (uint32_t)ms : 0);
    } else if (strcmp(line, "reset") == 0) {
        app_controller_factory_reset();
    } else if (line[0] != '\0') {
        ESP_LOGW(TAG, "unknown command '%s'", line);
    }
}

static int read_char(uint8_t *ch)
{
    return usb_serial_jtag_read_bytes(ch, 1, portMAX_DELAY);
}

static void console_task(void *arg)
{
    char line[CONSOLE_LINE_MAX];
    size_t len = 0;
    for (;;) {
        uint8_t ch;
        if (read_char(&ch) != 1) continue;
        if (ch == '\r' || ch == '\n') {
            line[len] = '\0';
            len = 0;
            run_command(line);
        } else if (len < CONSOLE_LINE_MAX - 1) {
            line[len++] = (char)ch;
        }
    }
}

void debug_console_start(void)
{
    /* 装驱动后让日志输出也改走驱动，避免驱动和直写寄存器两条路径抢同一个 FIFO。
     * 电脑没在读时，日志最多等 50 ms 就丢弃，不会卡住业务 */
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) {
        ESP_LOGW(TAG, "USB Serial/JTAG driver install failed, console disabled");
        return;
    }
    usb_serial_jtag_vfs_use_driver();
    xTaskCreate(console_task, "console", 3072, NULL, 2, NULL);
    ESP_LOGI(TAG, "debug commands on USB Serial/JTAG (Type-C)");
}
