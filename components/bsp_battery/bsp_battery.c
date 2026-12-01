#include "bsp_battery.h"

#include <stdlib.h>
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SAMPLE_COUNT        16
#define TRIM_COUNT          4       /* 排序后两端各丢弃的样本数 */
#define SAMPLE_GAP_MS       2

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static bsp_battery_config_t s_config;

static adc_atten_t to_atten(int db)
{
    return db >= 12 ? ADC_ATTEN_DB_12 : db >= 6 ? ADC_ATTEN_DB_6 : db >= 2 ? ADC_ATTEN_DB_2_5
                                                                            : ADC_ATTEN_DB_0;
}

static int compare_int(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}

esp_err_t bsp_battery_init(const bsp_battery_config_t *config)
{
    if (!config || config->divider_den == 0) return ESP_ERR_INVALID_ARG;
    s_config = *config;
    const adc_atten_t atten = to_atten(config->atten_db);

    const adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = ADC_UNIT_1};
    esp_err_t ret = adc_oneshot_new_unit(&unit_config, &s_adc);
    if (ret != ESP_OK) return ret;

    const adc_oneshot_chan_cfg_t channel_config = {
        .atten = atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ret = adc_oneshot_config_channel(s_adc, config->adc_channel, &channel_config);
    if (ret != ESP_OK) return ret;

    const adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1,
        .chan = config->adc_channel,
        .atten = atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    return adc_cali_create_scheme_curve_fitting(&cali_config, &s_cali);
}

esp_err_t bsp_battery_read_mv(uint32_t *mv)
{
    if (!s_adc || !s_cali) return ESP_ERR_INVALID_STATE;
    int samples[SAMPLE_COUNT];
    for (int i = 0; i < SAMPLE_COUNT; ++i) {
        int raw = 0;
        esp_err_t ret = adc_oneshot_read(s_adc, s_config.adc_channel, &raw);
        if (ret == ESP_OK) ret = adc_cali_raw_to_voltage(s_cali, raw, &samples[i]);
        if (ret != ESP_OK) return ret;
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_GAP_MS));
    }
    qsort(samples, SAMPLE_COUNT, sizeof(samples[0]), compare_int);
    int sum = 0;
    for (int i = TRIM_COUNT; i < SAMPLE_COUNT - TRIM_COUNT; ++i) sum += samples[i];
    const int adc_mv = sum / (SAMPLE_COUNT - 2 * TRIM_COUNT);
    const int battery_mv =
        adc_mv * s_config.divider_num / s_config.divider_den + s_config.offset_mv;
    *mv = battery_mv > 0 ? (uint32_t)battery_mv : 0;
    return ESP_OK;
}
