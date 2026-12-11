#include "debug_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "app_controller.h"
#include "ble_service.h"
#include "bsp_board.h"
#include "bsp_time.h"
#include "bsp_util.h"
#include "buttons.h"
#include "esp32s3_console.h"
#include "esp_log.h"
#include "indicators.h"

static const char *TAG = "console";

/* argv[1] 的数字，没有参数时返回 fallback */
static long arg_number(int argc, char **argv, long fallback)
{
    return argc > 1 ? strtol(argv[1], NULL, 10) : fallback;
}

/* 模拟按住 mask 指定的键 hold_ms 后松开（与真实按键走同一条去抖和业务路径） */
static void hold(uint32_t mask, uint32_t hold_ms)
{
    buttons_inject(mask, true);
    bsp_delay_ms(hold_ms);
    buttons_inject(mask, false);
}

static int cmd_hello(int argc, char **argv)
{
    hold(BUTTON_HELLO, 100);
    return 0;
}

static int cmd_short(int argc, char **argv)
{
    hold(BUTTON_VOICE, 100);
    return 0;
}

static int cmd_rec(int argc, char **argv)
{
    /* 长按：按住时长 = 600 ms 长按阈值 + 录音时长 */
    const long ms = arg_number(argc, argv, 0);
    if (ms <= 0 || ms > 60000) return 1;
    hold(BUTTON_VOICE, APP_BTN_LONG_PRESS_MS + (uint32_t)ms);
    return 0;
}

static int cmd_press(int argc, char **argv)
{
    buttons_inject(BUTTON_VOICE, true);
    return 0;
}

static int cmd_release(int argc, char **argv)
{
    buttons_inject(BUTTON_VOICE, false);
    return 0;
}

static int cmd_factory(int argc, char **argv)
{
    hold(BUTTON_HELLO | BUTTON_VOICE, APP_BTN_FACTORY_RESET_MS + 500);
    return 0;
}

static int cmd_quiet(int argc, char **argv)
{
    if (!APP_QUIET_MODE_ENABLED) {
        ESP_LOGW(TAG, "quiet mode is disabled (APP_QUIET_MODE_ENABLED = 0)");
        return 1;
    }
    hold(BUTTON_HELLO | BUTTON_VOICE, APP_BTN_QUIET_MS + 500);
    return 0;
}

static int cmd_tone(int argc, char **argv)
{
    const long ms = arg_number(argc, argv, 2000);
    app_controller_debug_add_tone(ms > 0 ? (uint32_t)ms : 2000);
    return 0;
}

static int cmd_fh(int argc, char **argv)
{
    const long s = arg_number(argc, argv, 0);
    if (s <= 0) return 1;
    app_controller_debug_advance_family_hello((uint32_t)s);
    return 0;
}

static int cmd_inbox(int argc, char **argv)
{
    app_controller_debug_list_inbox();
    return 0;
}

static int cmd_uid(int argc, char **argv)
{
    char id_hex[BLE_SERVICE_DEVICE_ID_HEX_SIZE];
    ble_service_get_device_id_hex(id_hex);
    printf("LUCKYLINK_UID=%s\n", id_hex);
    return fflush(stdout) == EOF;
}

static int cmd_status(int argc, char **argv)
{
    app_snapshot_t s;
    app_controller_get_snapshot(&s);
    ESP_LOGI(TAG,
             "state=%d ready=%d connected=%d authorized=%d owner=%d mtu=%u pairing=%us "
             "bat=%umV level=%d hello=%lu clip=%d id=%lu size=%lu acked=%lu "
             "inbox=%u unplayed=%u play=%d playing=%lu rx=%lu %lu/%lu family=%d lit=%d %lus msg='%s'",
             s.state, s.ready, s.link.connected, s.link.authorized, s.link.has_owner,
             s.link.mtu, s.link.pairing_remaining_s, s.battery.mv, s.battery.level,
             (unsigned long)s.hello_pending, s.has_clip, (unsigned long)s.clip.id,
             (unsigned long)s.clip.size, (unsigned long)s.upload_acked, s.inbox_count,
             s.inbox_unplayed, s.play_enabled, (unsigned long)s.playing_msg,
             (unsigned long)s.rx_msg, (unsigned long)s.rx_received, (unsigned long)s.rx_size,
             s.family_hello, s.family_hello_lit, (unsigned long)s.family_hello_s, s.message);
    return 0;
}

static int cmd_bat(int argc, char **argv)
{
    /* bat：即时测一次；bat cal <万用表 mV>：校准；bat reset：清除校准 */
    if (!battery_available()) {
        ESP_LOGW(TAG, "battery reading disabled or unavailable (BOARD_BAT_ENABLED)");
        return 1;
    }
    battery_reading_t r;
    esp_err_t ret;
    if (argc > 2 && strcmp(argv[1], "cal") == 0) {
        const long ref = strtol(argv[2], NULL, 10);
        if (ref <= 0 || ref > UINT16_MAX) return 1;
        ret = battery_calibrate((uint16_t)ref, &r);
    } else if (argc == 2 && strcmp(argv[1], "reset") == 0) {
        ret = battery_calibration_reset();
        if (ret == ESP_OK) ret = battery_measure(&r);
    } else if (argc == 1) {
        ret = battery_measure(&r);
    } else {
        return 1;
    }
    if (ret != ESP_OK) ESP_LOGW(TAG, "bat: %s", esp_err_to_name(ret));

    battery_status_t s;
    battery_get(&s);
    ESP_LOGI(TAG,
             "bat now: raw=%umV cal=%umV (gain %ld/10000 offset %dmV calibrated=%d loaded=%d) | "
             "status: mv=%u load_mv=%u level=%d loaded=%d",
             r.raw_mv, r.mv, (long)r.gain_e4, r.offset_mv, r.calibrated, r.loaded, s.mv,
             s.load_mv, s.level, s.loaded);
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_rainbow(int argc, char **argv)
{
    /* rainbow [一圈毫秒数] / rainbow off：与 APP 的 RGB_TEST 命令相同 */
    if (argc > 1 && strcmp(argv[1], "off") == 0) {
        indicators_set_rainbow(false, 0);
    } else {
        const long ms = arg_number(argc, argv, 0);
        indicators_set_rainbow(true, ms > 0 ? (uint32_t)ms : 0);
    }
    return 0;
}

static int cmd_reset(int argc, char **argv)
{
    app_controller_factory_reset();
    return 0;
}

/* 出货：恢复出厂后深睡，任一按键唤醒（响提示音、开放配对）。挂坠只通过这条指令睡眠 */
static int cmd_ship(int argc, char **argv)
{
    ESP_LOGW(TAG, "factory reset, then deep sleep until a key press");
    app_controller_factory_reset_sleep();
    return 0;
}

static int cmd_ota(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "confirm") == 0) {
        const esp_err_t ret = bsp_ota_confirm_app();
        ESP_LOGI(TAG, "ota confirm -> %s", esp_err_to_name(ret));
        return ret == ESP_OK ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "rollback") == 0) {
        const esp_err_t ret = bsp_ota_rollback_now();
        ESP_LOGW(TAG, "ota rollback -> %s", esp_err_to_name(ret));
        return ret == ESP_OK ? 0 : 1;
    }
    bsp_ota_diag_t diag;
    bsp_ota_status_t st;
    bsp_ota_get_diag(&diag);
    bsp_ota_get_status(&st);
    ESP_LOGI(TAG,
             "running='%s'@0x%lx(%luKB) target='%s'@0x%lx(%luKB) pending_verify=%d "
             "can_rollback=%d last_invalid='%s' session=%lu phase=%d %u%% (%lu/%lu)",
             diag.running_label, (unsigned long)diag.running_addr,
             (unsigned long)(diag.running_size >> 10), diag.target_label,
             (unsigned long)diag.target_addr, (unsigned long)(diag.target_size >> 10),
             diag.pending_verify, diag.rollback_possible, diag.last_invalid_label,
             (unsigned long)st.session_id, st.phase, st.percent,
             (unsigned long)st.written_bytes, (unsigned long)st.total_bytes);
    return 0;
}

static const esp32s3_console_cmd_t s_commands[] = {
    {"hello", "press key1 once", cmd_hello},
    {"short", "short-press key2 (play / stop)", cmd_short},
    {"rec", "rec <ms>: hold key2 to record ms", cmd_rec},
    {"press", "press key2 (no release)", cmd_press},
    {"release", "release key2", cmd_release},
    {"factory", "hold both keys 8 s (factory reset)", cmd_factory},
    {"quiet", "hold both keys 5.5 s (quiet mode, if enabled)", cmd_quiet},
    {"tone", "tone [ms]: add a test tone message", cmd_tone},
    {"fh", "fh <s>: fast-forward family hello timer", cmd_fh},
    {"inbox", "print the playlist", cmd_inbox},
    {"uid", "print the device ID for its pairing QR label", cmd_uid},
    {"status", "print controller state", cmd_status},
    {"bat", "bat | bat cal <meter mV> | bat reset: battery voltage", cmd_bat},
    {"ota", "ota [confirm | rollback]: OTA partition & rollback status", cmd_ota},
    {"rainbow", "rainbow [ms] | rainbow off: RGB test", cmd_rainbow},
    {"reset", "factory reset now, then restart", cmd_reset},
    {"ship", "factory reset, then sleep until a key press (shipping)", cmd_ship},
};

void debug_console_start(void)
{
    const esp32s3_console_config_t config = {
        .commands = s_commands,
        .command_count = BSP_ARRAY_SIZE(s_commands),
        .task_stack = APP_TASK_CONSOLE_STACK,
        .task_priority = APP_TASK_CONSOLE_PRIO,
        .line_max = 48,
    };
    if (esp32s3_console_start(&config) != ESP_OK) {
        ESP_LOGW(TAG, "USB Serial/JTAG console unavailable");
    }
}
