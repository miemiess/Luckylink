#include "dashboard.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "app_controller.h"
#include "board_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd.h"

#define REFRESH_MS 200

/* 状态区：16 号字，每行 39 个字符 */
#define STATUS_FONT 16
#define STATUS_X 4
#define STATUS_CHARS ((LCD_WIDTH - STATUS_X) / (STATUS_FONT / 2))
#define TITLE_CHARS 32 /* 标题行右边留给模拟 RGB 灯 */

/* 调试信息区：12 号字，8 行，每行 52 个字符 */
#define LOG_FONT 12
#define LOG_X 4
#define LOG_Y 118
#define LOG_PITCH 14
#define LOG_LINES 8
#define LOG_CHARS ((LCD_WIDTH - LOG_X) / (LOG_FONT / 2))
#define LOG_MAX_WRAP 2 /* 一条日志最多折成几行，再长就截断 */

/* ---------------- 状态区 ---------------- */

typedef struct
{
    uint16_t y;
    uint8_t chars; /* 行宽（字符数），不足的部分补空格以盖住旧内容 */
    uint16_t color;
    char shown[48]; /* 屏幕上已有的内容，没变化就不重画 */
} line_t;

enum
{
    LINE_TITLE,
    LINE_BLE,
    LINE_STATE,
    LINE_BATTERY,
    LINE_CLIP,
    LINE_INBOX,
    LINE_COUNT,
};

static line_t s_lines[LINE_COUNT] = {
    [LINE_TITLE] = {2, TITLE_CHARS, LCD_CYAN},
    [LINE_BLE] = {22, STATUS_CHARS, LCD_WHITE},
    [LINE_STATE] = {40, STATUS_CHARS, LCD_WHITE},
    [LINE_BATTERY] = {58, STATUS_CHARS, LCD_WHITE},
    [LINE_CLIP] = {76, STATUS_CHARS, LCD_WHITE},
    [LINE_INBOX] = {94, STATUS_CHARS, LCD_WHITE},
};

static void show_line(int index, const char *text)
{
    line_t *line = &s_lines[index];
    char padded[sizeof(line->shown)];
    snprintf(padded, sizeof(padded), "%-*.*s", line->chars, line->chars, text);
    if (strcmp(padded, line->shown) == 0)
        return;
    lcd_show_string(STATUS_X, line->y, padded, STATUS_FONT, line->color);
    memcpy(line->shown, padded, sizeof(padded));
}

static const char *state_name(ll_main_state_t state)
{
    switch (state)
    {
    case LL_STATE_BOOT:
        return "BOOT";
    case LL_STATE_IDLE:
        return "IDLE";
    case LL_STATE_RECORDING:
        return "RECORDING";
    case LL_STATE_FINALIZING:
        return "FINALIZING";
    case LL_STATE_CLIP_PENDING:
        return "CLIP_PENDING";
    case LL_STATE_UPLOADING:
        return "UPLOADING";
    default:
        return "FAULT";
    }
}

static void show_status(const app_snapshot_t *s)
{
    char text[48];

    snprintf(text, sizeof(text), "%s  fw %s", ble_service_device_name(), APP_FW_VERSION);
    show_line(LINE_TITLE, text);

    if (s->link.pairing_remaining_s > 0 && !s->link.authorized)
    {
        snprintf(text, sizeof(text), "BLE: PAIRING %us", s->link.pairing_remaining_s);
    }
    else if (s->ready)
    {
        snprintf(text, sizeof(text), "BLE: READY  MTU %u", s->link.mtu);
    }
    else if (s->link.connected)
    {
        snprintf(text, sizeof(text), "BLE: CONNECTED %s",
                 s->link.authorized ? "(no session)" : "(not authorized)");
    }
    else
    {
        snprintf(text, sizeof(text), "BLE: ADVERTISING %s",
                 s->link.has_owner ? "(bonded)" : "(no owner)");
    }
    show_line(LINE_BLE, text);

    if (s->state == LL_STATE_RECORDING)
    {
        snprintf(text, sizeof(text), "State: RECORDING %lu.%lus",
                 (unsigned long)(s->record_ms / 1000),
                 (unsigned long)(s->record_ms % 1000 / 100));
    }
    else
    {
        snprintf(text, sizeof(text), "State: %s", state_name(s->state));
    }
    show_line(LINE_STATE, text);

    static const char *const levels[] = {"unknown", "normal", "LOW", "CRITICAL"};
    if (s->battery.level == BATTERY_UNKNOWN)
    {
        snprintf(text, sizeof(text), "Bat: unknown  HELLO waiting: %lu",
                 (unsigned long)s->hello_pending);
    }
    else
    {
        snprintf(text, sizeof(text), "Bat: %u.%02uV %s  HELLO waiting: %lu",
                 s->battery.mv / 1000, s->battery.mv % 1000 / 10, levels[s->battery.level],
                 (unsigned long)s->hello_pending);
    }
    show_line(LINE_BATTERY, text);

    const unsigned long seconds = s->clip.size / LL_AUDIO_BYTES_PER_SEC;
    const unsigned long tenths =
        s->clip.size % LL_AUDIO_BYTES_PER_SEC * 10 / LL_AUDIO_BYTES_PER_SEC;
    if (!s->has_clip)
    {
        snprintf(text, sizeof(text), "Clip: none");
    }
    else if (s->state == LL_STATE_UPLOADING && s->clip.size > 0)
    {
        snprintf(text, sizeof(text), "Clip #%lu %lu.%lus uploading %lu%%",
                 (unsigned long)s->clip.id, seconds, tenths,
                 (unsigned long)((uint64_t)s->upload_acked * 100 / s->clip.size));
    }
    else
    {
        snprintf(text, sizeof(text), "Clip #%lu %lu.%lus waiting for APP",
                 (unsigned long)s->clip.id, seconds, tenths);
    }
    show_line(LINE_CLIP, text);

    /* 下行：正在接收 / 正在播放 / 收件箱概况 */
    if (s->rx_msg != 0 && s->rx_size > 0)
    {
        snprintf(text, sizeof(text), "Msg #%lu receiving %lu%%  list %u",
                 (unsigned long)s->rx_msg,
                 (unsigned long)((uint64_t)s->rx_received * 100 / s->rx_size),
                 s->inbox_unplayed);
    }
    else if (s->playing_msg != 0)
    {
        snprintf(text, sizeof(text), "Msg #%lu PLAYING  list %u",
                 (unsigned long)s->playing_msg, s->inbox_unplayed);
    }
    else
    {
        snprintf(text, sizeof(text), "List %u  play %s%s", s->inbox_unplayed,
                 s->play_enabled ? "ON" : "OFF",
                 !s->family_hello ? "" : s->family_hello_lit ? "  HI!" : "  hi(pause)");
    }
    show_line(LINE_INBOX, text);
}

/* ---------------- 调试信息区 ---------------- */

typedef struct
{
    char text[LOG_CHARS + 1];
    char level; /* 'E' / 'W' / 'I' */
} log_line_t;

/* 这些模块的普通日志（I 级）会显示在屏幕上，并换成较短的名字；
 * 其余模块只显示警告和错误 */
static const struct
{
    const char *tag;
    const char *short_name;
} LOG_TAGS[] = {
    {"app", "app"},
    {"ble_service", "ble"},
    {"recorder", "rec"},
    {"clip_store", "clip"},
    {"event_store", "evt"},
    {"audio_transfer", "xfer"},
    {"battery", "bat"},
    {"board", "board"},
    {"main", "main"},
    {"console", "dbg"},
    {"lcd", "lcd"},
    {"inbox_store", "inbox"},
    {"rx_transfer", "rx"},
    {"player", "play"},
    {"audio_hw", "audio"},
};

static log_line_t s_log[LOG_LINES];
static uint32_t s_log_total; /* 累计写入的行数；最新一行在 (total - 1) % LINES */
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_previous_vprintf;

static void log_push(char level, const char *text, size_t len)
{
    portENTER_CRITICAL(&s_log_mux);
    log_line_t *line = &s_log[s_log_total % LOG_LINES];
    memcpy(line->text, text, len);
    line->text[len] = '\0';
    line->level = level;
    s_log_total++;
    portEXIT_CRITICAL(&s_log_mux);
}

/* 解析一条 ESP-IDF 日志（"I (1234) tag: message"，前后可能带颜色转义），取出要显示的内容 */
static void log_capture(char *line)
{
    char *p = line;
    if (*p == '\033')
    { /* 跳过开头的颜色转义序列 */
        p = strchr(p, 'm');
        if (!p)
            return;
        ++p;
    }
    const char level = *p;
    if ((level != 'E' && level != 'W' && level != 'I') || p[1] != ' ' || p[2] != '(')
        return;
    char *tag = strstr(p, ") ");
    if (!tag)
        return;
    tag += 2;
    char *message = strstr(tag, ": ");
    if (!message)
        return;
    *message = '\0';
    message += 2;
    char *end = strpbrk(message, "\033\r\n"); /* 去掉结尾的颜色复位和换行 */
    if (end)
        *end = '\0';

    const char *name = (level == 'I') ? NULL : tag;
    for (size_t i = 0; i < sizeof(LOG_TAGS) / sizeof(LOG_TAGS[0]); ++i)
    {
        if (strcmp(tag, LOG_TAGS[i].tag) == 0)
        {
            name = LOG_TAGS[i].short_name;
            break;
        }
    }
    if (!name)
        return;

    char text[LOG_MAX_WRAP * LOG_CHARS + 1];
    const int len = snprintf(text, sizeof(text), "%s: %s", name, message);
    size_t remaining = len < (int)sizeof(text) ? (size_t)len : sizeof(text) - 1;
    for (const char *segment = text; remaining > 0;)
    {
        const size_t count = remaining < LOG_CHARS ? remaining : LOG_CHARS;
        log_push(level, segment, count);
        segment += count;
        remaining -= count;
    }
}

/* 日志输出钩子：先抄一份给屏幕，再交给原来的输出（串口）。
 * 这里只把文字放进环形缓冲区，不操作 LCD，所以可以在任何任务里被调用 */
static int log_vprintf(const char *format, va_list args)
{
    char line[160];
    va_list copy;
    va_copy(copy, args);
    const int len = vsnprintf(line, sizeof(line), format, copy);
    va_end(copy);
    if (len > 0)
        log_capture(line);
    return s_previous_vprintf ? s_previous_vprintf(format, args) : vprintf(format, args);
}

static void show_log(void)
{
    static uint32_t shown_total;
    static log_line_t lines[LOG_LINES];

    portENTER_CRITICAL(&s_log_mux);
    const uint32_t total = s_log_total;
    if (total != shown_total)
    {
        /* 按从旧到新的顺序取出，最新的一行显示在最下面 */
        const uint32_t count = total < LOG_LINES ? total : LOG_LINES;
        for (uint32_t i = 0; i < LOG_LINES; ++i)
        {
            if (i < count)
            {
                lines[i] = s_log[(total - count + i) % LOG_LINES];
            }
            else
            {
                lines[i] = (log_line_t){.text = "", .level = 'I'};
            }
        }
    }
    portEXIT_CRITICAL(&s_log_mux);
    if (total == shown_total)
        return;
    shown_total = total;

    for (int i = 0; i < LOG_LINES; ++i)
    {
        char padded[LOG_CHARS + 1];
        snprintf(padded, sizeof(padded), "%-*s", LOG_CHARS, lines[i].text);
        const uint16_t color = lines[i].level == 'E'   ? LCD_RED
                               : lines[i].level == 'W' ? LCD_YELLOW
                                                       : LCD_RGB565(170, 170, 170);
        lcd_show_string(LOG_X, LOG_Y + i * LOG_PITCH, padded, LOG_FONT, color);
    }
}

/* ---------------- 任务 ---------------- */

static void dashboard_task(void *arg)
{
    /* 不清屏：lcd_init() 已经清成黑色，而指示灯任务可能已经画好了圆点 */
    lcd_draw_hline(0, LOG_Y - 4, LCD_WIDTH, LCD_GRAY);

    for (;;)
    {
        app_snapshot_t snapshot;
        app_controller_get_snapshot(&snapshot);
        show_status(&snapshot);
        show_log();
        vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
    }
}

void dashboard_log_init(void)
{
    if (s_previous_vprintf)
        return;
    s_previous_vprintf = esp_log_set_vprintf(log_vprintf);
}

void dashboard_start(void)
{
    xTaskCreate(dashboard_task, "dashboard", 4096, NULL, 2, NULL);
}