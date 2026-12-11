#include "battery.h"

#include <math.h>
#include <stdlib.h>
#include "app_config.h"
#include "bsp_board.h"
#include "bsp_util.h"
#include "esp32s3_nvs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CONFIRM_COUNT           3       /* 切换分级需要的连续采样次数 */
#define BOOT_SETTLE_MS          200     /* 上电后等分压点的 RC 稳定 */

/* 原型电压分级（规范第 11 节的可配置默认值） */
#define LOW_ENTER_MV            3650
#define LOW_EXIT_MV             3750
#define CRITICAL_ENTER_MV       3400
#define CRITICAL_EXIT_MV        3550

/* 本机校准：Vbat = raw × gain_e4 / 10000 + offset_mv */
#define NVS_NAMESPACE           "ll_bat"
#define NVS_KEY_CAL             "cal"
#define CAL_VERSION             1
#define GAIN_ONE                10000
#define GAIN_MIN                9000    /* 超出 ±10% 说明参考值或电路有问题，拒绝写入 */
#define GAIN_MAX                11000
#define OFFSET_LIMIT_MV         300

typedef struct {
    uint16_t version;
    int16_t offset_mv;
    int32_t gain_e4;
    uint16_t point_raw_mv;      /* 最近一次校准点：原始电压，0 为没有 */
    uint16_t point_ref_mv;      /*               万用表电压 */
} battery_cal_t;

static const char *TAG = "battery";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* 以下由 s_mux 保护 */
static battery_status_t s_status = {.percent = 255, .level = BATTERY_UNKNOWN};
static battery_cal_t s_cal = {.version = CAL_VERSION, .gain_e4 = GAIN_ONE};
static bool s_calibrated;
static uint32_t s_load_mask;
static TickType_t s_load_since;
static bool s_refresh_req;

static bool s_enabled;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_adc_lock;    /* oneshot 读取不可重入：采样任务、控制台、OTA 共用 */
static nvs_handle_t s_nvs;
static bool s_nvs_ok;

static bool mv_valid(int32_t mv)
{
    return mv >= APP_BAT_VALID_MIN_MV && mv <= APP_BAT_VALID_MAX_MV;
}

static bool cal_valid(const battery_cal_t *cal)
{
    return cal->version == CAL_VERSION && cal->gain_e4 >= GAIN_MIN && cal->gain_e4 <= GAIN_MAX &&
           abs(cal->offset_mv) <= OFFSET_LIMIT_MV;
}

static int32_t scale(uint32_t raw_mv, int32_t gain_e4)
{
    return (int32_t)lroundf((float)raw_mv * (float)gain_e4 / GAIN_ONE);
}

static int32_t apply_cal(uint32_t raw_mv, const battery_cal_t *cal)
{
    return scale(raw_mv, cal->gain_e4) + cal->offset_mv;
}

/* 读一次 BSP 原始电压（已含分压比和板级偏移） */
static esp_err_t read_raw_mv(uint32_t *raw_mv)
{
    xSemaphoreTake(s_adc_lock, portMAX_DELAY);
    const esp_err_t ret = esp32s3_adc_battery_read_mv(bsp_board()->battery, raw_mv);
    xSemaphoreGive(s_adc_lock);
    return ret;
}

esp_err_t battery_measure(battery_reading_t *out)
{
    *out = (battery_reading_t){0};
    if (!s_enabled) return ESP_ERR_NOT_SUPPORTED;

    uint32_t raw = 0;
    const esp_err_t ret = read_raw_mv(&raw);
    if (ret != ESP_OK) return ret;

    portENTER_CRITICAL(&s_mux);
    const battery_cal_t cal = s_cal;
    out->calibrated = s_calibrated;
    out->loaded = s_load_mask != 0;
    portEXIT_CRITICAL(&s_mux);

    const int32_t mv = apply_cal(raw, &cal);
    out->raw_mv = (uint16_t)BSP_MIN(raw, (uint32_t)UINT16_MAX);
    out->mv = (uint16_t)BSP_CLAMP(mv, 0, UINT16_MAX);
    out->gain_e4 = cal.gain_e4;
    out->offset_mv = cal.offset_mv;
    return mv_valid(mv) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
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

typedef struct {
    battery_level_t candidate;
    int count;
} level_filter_t;

/* 把一次空载读数并入状态：分级需连续 CONFIRM_COUNT 次一致才切换 */
static void apply_rest_sample(battery_status_t *st, level_filter_t *f, bool ok, uint16_t mv)
{
    if (!ok) {
        st->mv = 0;
        st->level = BATTERY_UNKNOWN;
        f->count = 0;
        return;
    }
    st->mv = mv;
    const battery_level_t target = target_level(st->level, mv);
    if (st->level == BATTERY_UNKNOWN) {
        st->level = target;             /* 第一次有效读数直接采用 */
        f->count = 0;
    } else if (target == st->level) {
        f->count = 0;
    } else {
        if (target != f->candidate) {
            f->candidate = target;
            f->count = 0;
        }
        if (++f->count >= CONFIRM_COUNT) {
            st->level = target;
            f->count = 0;
        }
    }
}

/* 采一次并更新状态。负载期间（未超过 APP_BAT_LOAD_MAX_MS）只记带载电压，不参与分级 */
static void sample_once(level_filter_t *filter)
{
    battery_reading_t r;
    const bool ok = battery_measure(&r) == ESP_OK;

    portENTER_CRITICAL(&s_mux);
    const bool loaded = s_load_mask != 0;
    const bool long_load =
        loaded && (xTaskGetTickCount() - s_load_since) >= pdMS_TO_TICKS(APP_BAT_LOAD_MAX_MS);
    if (loaded) s_status.load_mv = ok ? r.mv : 0;
    /* 负载持续太久（异常状态卡住等）时不再等空载，带载读数也参与分级，避免严重低电量漏报 */
    if (!loaded || long_load) apply_rest_sample(&s_status, filter, ok, r.mv);
    s_status.percent = 255;             /* 未标定，不伪造百分比 */
    const battery_status_t st = s_status;
    portEXIT_CRITICAL(&s_mux);

    ESP_LOGD(TAG, "sample %s: raw=%u mv=%u level=%d%s", ok ? "ok" : "invalid", r.raw_mv, r.mv,
             st.level, loaded ? (long_load ? " (long load)" : " (loaded)") : "");
}

static void battery_task(void *arg)
{
    level_filter_t filter = {.candidate = BATTERY_UNKNOWN};
    bool force = true;                  /* 启动后立即测一次 */
    bool was_loaded = false;
    bool settle_pending = false;        /* 负载结束后等待补测 */
    TickType_t settle_due = 0;
    TickType_t last_sample = 0;

    vTaskDelay(pdMS_TO_TICKS(BOOT_SETTLE_MS));
    for (;;) {
        portENTER_CRITICAL(&s_mux);
        const bool loaded = s_load_mask != 0;
        if (s_refresh_req) force = true;
        s_refresh_req = false;
        portEXIT_CRITICAL(&s_mux);

        TickType_t now = xTaskGetTickCount();
        if (was_loaded && !loaded) {
            settle_pending = true;
            settle_due = now + pdMS_TO_TICKS(APP_BAT_SETTLE_MS);
        }
        if (loaded) settle_pending = false;
        was_loaded = loaded;

        const TickType_t period =
            pdMS_TO_TICKS(loaded ? APP_BAT_LOAD_PERIOD_MS : APP_BAT_SAMPLE_PERIOD_MS);
        const bool settle_due_now = settle_pending && (int32_t)(now - settle_due) >= 0;
        if (force || settle_due_now || now - last_sample >= period) {
            sample_once(&filter);
            last_sample = now;
            force = false;
            if (settle_due_now) settle_pending = false;
        }

        now = xTaskGetTickCount();
        TickType_t wait = period - BSP_MIN(now - last_sample, period);
        if (settle_pending) {
            const int32_t left = (int32_t)(settle_due - now);
            wait = BSP_MIN(wait, (TickType_t)BSP_MAX(left, 0));
        }
        ulTaskNotifyTake(pdTRUE, BSP_MAX(wait, (TickType_t)1));
    }
}

static void load_calibration(void)
{
    if (esp32s3_nvs_open(NVS_NAMESPACE, &s_nvs) != ESP_OK) {
        ESP_LOGW(TAG, "NVS unavailable, calibration will not persist");
        return;
    }
    s_nvs_ok = true;
    battery_cal_t cal;
    if (esp32s3_nvs_load_exact(s_nvs, NVS_KEY_CAL, &cal, sizeof(cal)) != ESP_OK) {
        ESP_LOGI(TAG, "no calibration, using gain 1.0000 offset 0 mV");
        return;
    }
    if (!cal_valid(&cal)) {
        ESP_LOGW(TAG, "stored calibration invalid, ignored");
        return;
    }
    portENTER_CRITICAL(&s_mux);
    s_cal = cal;
    s_calibrated = true;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "calibration: gain %ld/10000 offset %d mV", (long)cal.gain_e4, cal.offset_mv);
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
    s_adc_lock = xSemaphoreCreateMutex();
    if (!s_adc_lock) return ESP_ERR_NO_MEM;
    load_calibration();
    s_enabled = true;
    if (!APP_BAT_AUTO_SAMPLE) {
        /* 只按需读取：不采样、不分级，状态保持“未知”，不影响灯和业务 */
        ESP_LOGI(TAG, "battery on-demand read only, auto sampling off");
        return ESP_OK;
    }
    if (xTaskCreate(battery_task, "battery", APP_TASK_BATTERY_STACK, NULL,
                    APP_TASK_BATTERY_PRIO, &s_task) != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool battery_available(void)
{
    return s_enabled;
}

void battery_get(battery_status_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_mux);
}

void battery_set_load(uint32_t source, bool active)
{
    portENTER_CRITICAL(&s_mux);
    const uint32_t old = s_load_mask;
    s_load_mask = active ? (old | source) : (old & ~source);
    const bool changed = (old != 0) != (s_load_mask != 0);
    if (changed) {
        s_status.loaded = s_load_mask != 0;
        s_status.load_mv = 0;
        if (s_status.loaded) s_load_since = xTaskGetTickCount();
    }
    portEXIT_CRITICAL(&s_mux);
    if (changed && s_task) xTaskNotifyGive(s_task);
}

void battery_refresh(void)
{
    portENTER_CRITICAL(&s_mux);
    s_refresh_req = true;
    portEXIT_CRITICAL(&s_mux);
    if (s_task) xTaskNotifyGive(s_task);
}

esp_err_t battery_ota_check(uint16_t *mv)
{
    if (mv) *mv = 0;
    if (!s_enabled) return ESP_ERR_NOT_SUPPORTED;

    battery_reading_t r;
    const esp_err_t ret = battery_measure(&r);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "OTA check: battery reading failed: %s", esp_err_to_name(ret));
        return ret;
    }
    if (mv) *mv = r.mv;

    battery_status_t st;
    battery_get(&st);
    if (r.mv < APP_BAT_OTA_MIN_MV || st.level == BATTERY_LOW || st.level == BATTERY_CRITICAL) {
        ESP_LOGW(TAG, "OTA check: %u mV, level %d, need >= %u mV", r.mv, st.level,
                 (unsigned)APP_BAT_OTA_MIN_MV);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t battery_calibrate(uint16_t ref_mv, battery_reading_t *result)
{
    battery_reading_t dummy;
    battery_reading_t *r = result ? result : &dummy;
    *r = (battery_reading_t){0};
    if (!s_enabled) return ESP_ERR_NOT_SUPPORTED;
    if (!mv_valid(ref_mv)) return ESP_ERR_INVALID_ARG;

    battery_measure(r);                 /* 用的是旧校准，只取原始电压 */
    if (r->loaded) {
        ESP_LOGW(TAG, "calibrate refused: device under load");
        return ESP_ERR_INVALID_STATE;
    }
    if (!mv_valid(r->raw_mv)) {
        ESP_LOGW(TAG, "calibrate refused: raw reading %u mV out of range", r->raw_mv);
        return ESP_ERR_INVALID_RESPONSE;
    }

    portENTER_CRITICAL(&s_mux);
    battery_cal_t cal = s_cal;
    portEXIT_CRITICAL(&s_mux);

    const int32_t span = (int32_t)r->raw_mv - cal.point_raw_mv;
    const bool two_point = cal.point_raw_mv != 0 && abs(span) >= APP_BAT_CAL_MIN_SPAN_MV;
    if (two_point) {
        const float gain = (float)((int32_t)ref_mv - cal.point_ref_mv) / (float)span;
        cal.gain_e4 = (int32_t)lroundf(gain * GAIN_ONE);
    }
    cal.version = CAL_VERSION;
    const int32_t offset = (int32_t)ref_mv - scale(r->raw_mv, cal.gain_e4);
    cal.offset_mv = (int16_t)BSP_CLAMP(offset, INT16_MIN, INT16_MAX);
    cal.point_raw_mv = r->raw_mv;
    cal.point_ref_mv = ref_mv;
    if (!cal_valid(&cal)) {
        ESP_LOGW(TAG, "calibrate refused: gain %ld/10000 offset %d mV out of range "
                 "(wrong reference? use `bat reset` to drop old point)",
                 (long)cal.gain_e4, cal.offset_mv);
        return ESP_ERR_INVALID_ARG;
    }
    if (s_nvs_ok) {
        const esp_err_t ret = esp32s3_nvs_save(s_nvs, NVS_KEY_CAL, &cal, sizeof(cal));
        if (ret != ESP_OK) return ret;
    }

    portENTER_CRITICAL(&s_mux);
    s_cal = cal;
    s_calibrated = true;
    portEXIT_CRITICAL(&s_mux);

    r->mv = (uint16_t)apply_cal(r->raw_mv, &cal);
    r->gain_e4 = cal.gain_e4;
    r->offset_mv = cal.offset_mv;
    r->calibrated = true;
    ESP_LOGI(TAG, "%s calibration: raw %u mV -> ref %u mV, gain %ld/10000 offset %d mV",
             two_point ? "two-point" : "offset", r->raw_mv, ref_mv, (long)cal.gain_e4,
             cal.offset_mv);
    battery_refresh();
    return ESP_OK;
}

esp_err_t battery_calibration_reset(void)
{
    if (s_nvs_ok) {
        const esp_err_t ret = esp32s3_nvs_erase(s_nvs, NVS_KEY_CAL);
        if (ret != ESP_OK) return ret;
    }
    portENTER_CRITICAL(&s_mux);
    s_cal = (battery_cal_t){.version = CAL_VERSION, .gain_e4 = GAIN_ONE};
    s_calibrated = false;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "calibration cleared");
    battery_refresh();
    return ESP_OK;
}
