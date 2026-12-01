/*
 * 家人问候（规范 8.4）：APP_HELLO 到达后黄灯呼吸 5 分钟、暂停 10 分钟，循环；
 * 老人在呼吸期按 HELLO 键为“确认”，累计 12 小时没确认为“超时”。结果可靠回报给 APP。
 * 待确认的问候和未回报的结果都持久化，重启后接着计时。
 */
#include "app_priv.h"

#define KEY_FAMILY_HELLO        "fh"
#define KEY_FAMILY_RESULTS      "fh_res"

#define FAMILY_ON_S             (5 * 60)
#define FAMILY_CYCLE_S          (15 * 60)
#define FAMILY_MAX_S            (12 * 3600)
#define FAMILY_SAVE_PERIOD_S    60      /* 计时每分钟持久化一次 */

static void family_save(void)
{
    esp32s3_nvs_save(g_app.nvs, KEY_FAMILY_HELLO, &g_app.family,
                 g_app.family.id ? sizeof(g_app.family) : 0);
    esp32s3_nvs_save(g_app.nvs, KEY_FAMILY_RESULTS, g_app.family_results,
                 g_app.family_result_count * sizeof(app_family_result_t));
    g_app.family_saved_s = g_app.family.pending_s;
}

static void update_light(void)
{
    if (app_family_lit()) {
        indicators_start_family_hello();
    } else {
        indicators_stop_family_hello();
    }
}

static void send_result(const app_family_result_t *result)
{
    app_send_event(LL_EVT_APP_HELLO_RESULT, LL_OK, result->id, result->result,
                   result->elapsed_s);
}

void app_family_load(void)
{
    if (esp32s3_nvs_load_exact(g_app.nvs, KEY_FAMILY_HELLO, &g_app.family, sizeof(g_app.family)) !=
        ESP_OK) {
        g_app.family = (app_family_hello_t){0};
    }
    size_t size = sizeof(g_app.family_results);
    g_app.family_result_count =
        esp32s3_nvs_load(g_app.nvs, KEY_FAMILY_RESULTS, g_app.family_results, &size) == ESP_OK
            ? size / sizeof(app_family_result_t)
            : 0;
    g_app.family_saved_s = g_app.family.pending_s;
    g_app.family_tick_us = bsp_time_us();
    update_light();     /* 重启前还没确认的家人问候继续提示 */
}

void app_family_reset(void)
{
    g_app.family = (app_family_hello_t){0};
    g_app.family_result_count = 0;
    family_save();
    update_light();
}

/* 黄灯是否在呼吸期：每 15 分钟的前 5 分钟 */
bool app_family_lit(void)
{
    return g_app.family.id != 0 && g_app.family.pending_s % FAMILY_CYCLE_S < FAMILY_ON_S;
}

/* 收到新的家人问候：替换掉还没确认的旧问候，重新开始计时 */
void app_family_start(uint32_t id)
{
    g_app.family = (app_family_hello_t){.id = id};
    g_app.family_tick_us = bsp_time_us();
    family_save();
    update_light();
    app_set_message("Family says hello (#%lu)", (unsigned long)id);
}

/* 结束待确认的问候，结果排队等 APP 确认 */
void app_family_finish(ll_hello_result_t result)
{
    if (g_app.family.id == 0) return;
    if (g_app.family_result_count == APP_FAMILY_RESULTS_MAX) {
        g_app.family_result_count =
            BSP_ARRAY_REMOVE(g_app.family_results, g_app.family_result_count, 0);
    }
    g_app.family_results[g_app.family_result_count++] = (app_family_result_t){
        .id = g_app.family.id, .result = result, .elapsed_s = g_app.family.pending_s,
    };
    app_set_message("Family hello #%lu %s", (unsigned long)g_app.family.id,
                    result == LL_HELLO_CONFIRMED ? "confirmed" : "timed out");
    g_app.family = (app_family_hello_t){0};
    family_save();
    update_light();
    g_app.family_retry.inflight = 0;    /* 让结果尽快发出 */
}

void app_family_advance(uint32_t seconds)
{
    if (g_app.family.id == 0) return;
    g_app.family.pending_s += seconds;
    if (g_app.family.pending_s >= FAMILY_MAX_S) {
        app_family_finish(LL_HELLO_TIMEOUT);
        return;
    }
    if (g_app.family.pending_s - g_app.family_saved_s >= FAMILY_SAVE_PERIOD_S) family_save();
    update_light();
}

/* 每秒调用：累计等待时间 */
void app_family_tick(void)
{
    const int64_t now = bsp_time_us();
    if (g_app.family.id == 0) {
        g_app.family_tick_us = now;
        return;
    }
    const int64_t elapsed = now - g_app.family_tick_us;
    if (elapsed < 1000000) return;
    g_app.family_tick_us += elapsed / 1000000 * 1000000;
    app_family_advance((uint32_t)(elapsed / 1000000));
}

void app_family_ack_result(uint32_t id)
{
    for (size_t i = 0; i < g_app.family_result_count; ++i) {
        if (g_app.family_results[i].id != id) continue;
        g_app.family_result_count =
            BSP_ARRAY_REMOVE(g_app.family_results, g_app.family_result_count, i);
        family_save();
        return;
    }
}

/* 握手快照：一次发出全部未确认的结果，最早的一条进入重发计时 */
void app_family_send_results(void)
{
    for (size_t i = 0; i < g_app.family_result_count; ++i) send_result(&g_app.family_results[i]);
    if (g_app.family_result_count) {
        app_retry_sent(&g_app.family_retry, g_app.family_results[0].id, bsp_time_us());
    }
}

/* 结果和上行 HELLO 一样可靠送达 */
void app_family_result_service(void)
{
    if (g_app.family_result_count == 0) {
        g_app.family_retry.inflight = 0;
        return;
    }
    if (!app_ready()) return;
    const app_family_result_t *oldest = &g_app.family_results[0];
    if (app_retry_due(&g_app.family_retry, oldest->id, bsp_time_us())) send_result(oldest);
}
