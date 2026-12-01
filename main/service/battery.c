#include "battery.h"

#include "app_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CONFIRM_COUNT           3       /* 切换分级需要的连续采样次数 */

/* 原型电压分级（规范第 10 节的可配置默认值） */
#define LOW_ENTER_MV            3650
#define LOW_EXIT_MV             3750
#define CRITICAL_ENTER_MV       3400
#define CRITICAL_EXIT_MV        3550

static const char *TAG = "battery";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static battery_status_t s_status = {.mv = 0, .percent = 255, .level = BATTERY_UNKNOWN};

/* 读一次电池电压（mV）。读失败或超出合理范围返回 false */
static bool read_battery_mv(uint16_t *mv)
{
    uint32_t value = 0;
    if (esp32s3_adc_battery_read_mv(bsp_board()->battery, &value) != ESP_OK) return false;
    if (value < APP_BAT_VALID_MIN_MV || value > APP_BAT_VALID_MAX_MV) return false;
    *mv = (uint16_t)value;
    return true;
}

/* 按回差规则，由当前分级和新电压得到目标分级 */
static battery_level_t target_level(battery_level_t current, uint16_t mv)
{
    switch (current) {
    case BATTERY_CRITICAL:
        if (mv < CRITICAL_EXIT_MV) return BATTERY_CRITICAL;
        return mv < LOW_EXIT_MV ? BATTERY_LOW : BATTERY_NORMAL;
    case BATTERY_LOW:
        if (mv <= CRITICAL_ENTER_MV) return BATTERY_CRITICAL;
        return mv < LOW_EXIT_MV ? BATTERY_LOW : BATTERY_NORMAL;
    default:
        if (mv <= CRITICAL_ENTER_MV) return BATTERY_CRITICAL;
        return mv <= LOW_ENTER_MV ? BATTERY_LOW : BATTERY_NORMAL;
    }
}

static void battery_task(void *arg)
{
    battery_level_t candidate = BATTERY_UNKNOWN;
    int candidate_count = 0;

    vTaskDelay(pdMS_TO_TICKS(200));     /* 等分压点的 RC 稳定 */
    for (;;) {
        uint16_t mv = 0;
        battery_status_t next;
        portENTER_CRITICAL(&s_mux);
        next = s_status;
        portEXIT_CRITICAL(&s_mux);

        if (!read_battery_mv(&mv)) {
            next = (battery_status_t){.mv = 0, .percent = 255, .level = BATTERY_UNKNOWN};
            candidate_count = 0;
        } else {
            next.mv = mv;
            next.percent = 255;         /* 未标定，不伪造百分比 */
            const battery_level_t target = target_level(next.level, mv);
            if (next.level == BATTERY_UNKNOWN) {
                next.level = target;    /* 第一次有效读数直接采用 */
                candidate_count = 0;
            } else if (target == next.level) {
                candidate_count = 0;
            } else {
                if (target != candidate) {
                    candidate = target;
                    candidate_count = 0;
                }
                if (++candidate_count >= CONFIRM_COUNT) {
                    next.level = target;
                    candidate_count = 0;
                }
            }
        }

        portENTER_CRITICAL(&s_mux);
        s_status = next;
        portEXIT_CRITICAL(&s_mux);
        vTaskDelay(pdMS_TO_TICKS(APP_BAT_SAMPLE_PERIOD_MS));
    }
}

esp_err_t battery_init(void)
{
    const esp_err_t ret = bsp_board_battery_init();
    if (ret == ESP_ERR_NOT_SUPPORTED) {
        /* 板级配置屏蔽了电压读取：不启动采样，状态保持“未知” */
        ESP_LOGW(TAG, "battery reading disabled (BOARD_BAT_ENABLED = 0), level reported as unknown");
        return ESP_OK;
    }
    if (ret != ESP_OK) {
        /* 没有校准数据等：不按理想值换算，直接保持“未知” */
        ESP_LOGW(TAG, "battery ADC unavailable: %s", esp_err_to_name(ret));
        return ret;
    }
    if (xTaskCreate(battery_task, "battery", APP_TASK_BATTERY_STACK, NULL,
                    APP_TASK_BATTERY_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void battery_get(battery_status_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_mux);
}
