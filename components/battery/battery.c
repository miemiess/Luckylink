#include "battery.h"

#include <stdlib.h>
#include "board_config.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SAMPLE_COUNT            16
#define TRIM_COUNT              4       /* 排序后两端各丢弃的样本数 */
#define CONFIRM_COUNT           3       /* 切换分级需要的连续采样次数 */

/* 原型电压分级（规范第 10 节的可配置默认值） */
#define LOW_ENTER_MV            3650
#define LOW_EXIT_MV             3750
#define CRITICAL_ENTER_MV       3400
#define CRITICAL_EXIT_MV        3550

static const char *TAG = "battery";

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static battery_status_t s_status = {.mv = 0, .percent = 255, .level = BATTERY_UNKNOWN};

static int compare_int(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}

/* 读一次电池电压（mV）。读失败或超出合理范围返回 false */
static bool read_battery_mv(uint16_t *mv)
{
    int samples[SAMPLE_COUNT];
    for (int i = 0; i < SAMPLE_COUNT; ++i) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, BOARD_BAT_ADC_CHANNEL, &raw) != ESP_OK) return false;
        if (adc_cali_raw_to_voltage(s_cali, raw, &samples[i]) != ESP_OK) return false;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    qsort(samples, SAMPLE_COUNT, sizeof(samples[0]), compare_int);
    int sum = 0;
    for (int i = TRIM_COUNT; i < SAMPLE_COUNT - TRIM_COUNT; ++i) {
        sum += samples[i];
    }
    const int adc_mv = sum / (SAMPLE_COUNT - 2 * TRIM_COUNT);
    const int battery_mv =
        adc_mv * BOARD_BAT_DIVIDER_NUM / BOARD_BAT_DIVIDER_DEN + BOARD_BAT_OFFSET_MV;
    if (battery_mv < BOARD_BAT_VALID_MIN_MV || battery_mv > BOARD_BAT_VALID_MAX_MV) {
        return false;
    }
    *mv = (uint16_t)battery_mv;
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
        vTaskDelay(pdMS_TO_TICKS(BOARD_BAT_SAMPLE_PERIOD_MS));
    }
}

esp_err_t battery_init(void)
{
#if !BOARD_BAT_ENABLED
    /* 板级配置屏蔽了电压读取：不启动 ADC，状态保持“未知” */
    ESP_LOGW(TAG, "battery reading disabled (BOARD_BAT_ENABLED = 0), level reported as unknown");
    return ESP_OK;
#endif
    const adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = ADC_UNIT_1};
    esp_err_t ret = adc_oneshot_new_unit(&unit_config, &s_adc);
    if (ret != ESP_OK) return ret;

    /* 12 dB 衰减覆盖 4.2 V 电池经 1:2 分压后的 2.1 V */
    const adc_oneshot_chan_cfg_t channel_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ret = adc_oneshot_config_channel(s_adc, BOARD_BAT_ADC_CHANNEL, &channel_config);
    if (ret != ESP_OK) return ret;

    const adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1,
        .chan = BOARD_BAT_ADC_CHANNEL,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ret = adc_cali_create_scheme_curve_fitting(&cali_config, &s_cali);
    if (ret != ESP_OK) {
        /* 没有校准数据时不按理想 3.3 V/4095 换算，直接保持“未知” */
        ESP_LOGW(TAG, "ADC calibration unavailable: %s", esp_err_to_name(ret));
        return ret;
    }

    if (xTaskCreate(battery_task, "battery", 3072, NULL, 2, NULL) != pdPASS) {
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
