#include "debug_console.h"

#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "app_controller.h"
#include "bsp_console.h"
#include "buttons.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "indicators.h"

#define CONSOLE_LINE_MAX        48

static const char *TAG = "console";

/* 模拟按住 mask 指定的键 hold_ms 后松开（与真实按键走同一条去抖和业务路径） */
static void hold(uint32_t mask, uint32_t hold_ms)
{
    buttons_inject(mask, true);
    bsp_delay_ms(hold_ms);
    buttons_inject(mask, false);
}

/* "cmd 123" 形式的数字参数；没有参数返回 fallback */
static long number_arg(const char *line, size_t cmd_len, long fallback)
{
    return line[cmd_len] == ' ' ? strtol(line + cmd_len + 1, NULL, 10) : fallback;
}

static bool is(const char *line, const char *cmd)
{
    const size_t len = strlen(cmd);
    return strncmp(line, cmd, len) == 0 && (line[len] == '\0' || line[len] == ' ');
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

static void run_command(const char *line)
{
    if (is(line, "hello")) {
        hold(BUTTON_HELLO, 100);
    } else if (is(line, "rec")) {
        /* 长按：按住时长 = 600 ms 长按阈值 + 录音时长 */
        const long ms = number_arg(line, 3, 0);
        if (ms > 0 && ms <= 60000) hold(BUTTON_VOICE, APP_BTN_LONG_PRESS_MS + (uint32_t)ms);
    } else if (is(line, "short")) {
        hold(BUTTON_VOICE, 100);
    } else if (is(line, "press")) {
        buttons_inject(BUTTON_VOICE, true);
    } else if (is(line, "release")) {
        buttons_inject(BUTTON_VOICE, false);
    } else if (is(line, "factory")) {
        /* 两个键同时按住 8 秒：恢复出厂 */
        hold(BUTTON_HELLO | BUTTON_VOICE, APP_BTN_FACTORY_RESET_MS + 500);
    } else if (is(line, "tone")) {
        const long ms = number_arg(line, 4, 2000);
        app_controller_debug_add_tone(ms > 0 ? (uint32_t)ms : 2000);
    } else if (is(line, "fh")) {
        /* 家人问候计时快进，例如 fh 300 进入暂停期，fh 43200 触发 12 小时超时 */
        const long s = number_arg(line, 2, 0);
        if (s > 0) app_controller_debug_advance_family_hello((uint32_t)s);
    } else if (is(line, "inbox")) {
        app_controller_debug_list_inbox();
    } else if (is(line, "status")) {
        print_status();
    } else if (strcmp(line, "rainbow off") == 0) {
        indicators_set_rainbow(false, 0);
    } else if (is(line, "rainbow")) {
        /* rainbow [一圈毫秒数]：RGB 灯彩虹色循环，与 APP 的 RGB_TEST 命令相同 */
        const long ms = number_arg(line, 7, 0);
        indicators_set_rainbow(true, ms > 0 ? (uint32_t)ms : 0);
    } else if (is(line, "reset")) {
        app_controller_factory_reset();
    } else if (line[0] != '\0') {
        ESP_LOGW(TAG, "unknown command '%s'", line);
    }
}

static void console_task(void *arg)
{
    char line[CONSOLE_LINE_MAX];
    for (;;) {
        bsp_console_read_line(line, sizeof(line));
        run_command(line);
    }
}

void debug_console_start(void)
{
    if (bsp_console_init() != ESP_OK) {
        ESP_LOGW(TAG, "USB Serial/JTAG driver install failed, console disabled");
        return;
    }
    xTaskCreate(console_task, "console", APP_TASK_CONSOLE_STACK, NULL, APP_TASK_CONSOLE_PRIO,
                NULL);
    ESP_LOGI(TAG, "debug commands on USB Serial/JTAG (Type-C)");
}
