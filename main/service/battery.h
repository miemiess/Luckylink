/*
 * 电池电量监测（开发规范第 11 节）：周期读取 BSP 的电池电压，校准后分级。
 *  - APP_BAT_AUTO_SAMPLE = 0（当前）：不启动采样任务，只能用 battery_measure() 按需读取；
 *    battery_get() 一直是“未知”（0 mV），下面的周期采样、分级、负载规则都不生效；
 *  - 原始电压由 esp32s3_adc_battery 读取（ADC 曲线校准、16 次截尾平均、分压换算、板级偏移）；
 *  - 再按本机校准换算：Vbat = raw × gain + offset。校准存在 NVS 命名空间 "ll_bat"，
 *    恢复出厂不清除；用调试命令 `bat cal <万用表 mV>` 写入（两次不同电压可同时求出增益）；
 *  - 空闲每 APP_BAT_SAMPLE_PERIOD_MS 采样一次；录音 / 上传 / 播放 / OTA 等负载期间降频采样，
 *    读数只记作带载电压，不参与分级；负载结束等 APP_BAT_SETTLE_MS 后补测一次；
 *  - 低电量 / 严重低电量带回差，并要求连续 3 次有效（空载）采样才切换；
 *  - 读数不在合理的电池电压范围内时报“未知”，不把 0 mV 当作耗尽；
 *  - 电量百分比未标定，固定报 255；硬件没有充电检测，不报告充电状态。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    BATTERY_UNKNOWN = 0,
    BATTERY_NORMAL = 1,
    BATTERY_LOW = 2,
    BATTERY_CRITICAL = 3,
} battery_level_t;

typedef struct {
    uint16_t mv;            /* 最近一次空载电池电压（已校准），未知为 0 */
    uint16_t load_mv;       /* 当前负载期间最近一次读数，不在负载中或尚未读到为 0 */
    uint8_t percent;        /* 0..100，未知为 255 */
    battery_level_t level;
    bool loaded;            /* 当前处于负载期间 */
} battery_status_t;

/* 负载来源（位掩码），各模块只设置 / 清除自己的位 */
#define BATTERY_LOAD_AUDIO      (1u << 0)   /* 录音、上传、播放（控制器维护） */
#define BATTERY_LOAD_OTA        (1u << 1)   /* OTA 写 Flash 期间（OTA 模块维护） */
#define BATTERY_LOAD_TEST       (1u << 2)   /* 生产测试放音期间（测试模块维护） */

/* 一次即时测量的详细结果（调试和 OTA 前检查用） */
typedef struct {
    uint16_t raw_mv;        /* BSP 换算后的电压（含分压比、板级偏移），未做本机校准 */
    uint16_t mv;            /* 本机校准后的电压 */
    int32_t gain_e4;        /* 当前增益 ×10000 */
    int16_t offset_mv;      /* 当前偏移 */
    bool calibrated;        /* NVS 里有本机校准 */
    bool loaded;            /* 测量时处于负载期间 */
} battery_reading_t;

/* 初始化电压采样并启动周期采样任务。板级屏蔽电压读取时返回 ESP_OK，状态一直为未知 */
esp_err_t battery_init(void);

/* 电压读取可用（板级启用且 ADC 初始化成功） */
bool battery_available(void);

/* 读取最近一次的结果，可在任意任务调用 */
void battery_get(battery_status_t *out);

/* 设置 / 清除负载来源，可在任意任务调用；全部来源清除后会自动补测 */
void battery_set_load(uint32_t source, bool active);

/* 请采样任务尽快测一次（异步），例如 APP 连接后想要新鲜读数 */
void battery_refresh(void);

/* 立即测一次（同步，约 40 ms，不在中断里调用）。不更新分级 */
esp_err_t battery_measure(battery_reading_t *out);

/* OTA 前检查：即时测量空载电压，并结合当前分级判断能否开始 OTA。
 *   ESP_OK                 电量足够（*mv 为本次电压）
 *   ESP_ERR_INVALID_STATE  电压低于 APP_BAT_OTA_MIN_MV 或处于低电量 / 严重低电量（应回 LOW_BATTERY）
 *   ESP_ERR_NOT_SUPPORTED  板级未启用电压读取，无法判断（是否放行由 OTA 模块决定）
 *   其他                   读取失败或读数不合理，按电量未知处理
 * mv 可为 NULL。OTA 写 Flash 期间请 battery_set_load(BATTERY_LOAD_OTA, true)，
 * 结束（成功或失败）后清除；期间可用 battery_get() 的 level 判断是否需要中止。 */
esp_err_t battery_ota_check(uint16_t *mv);

/* 用万用表实测的电池电压 ref_mv 校准（需在空载时调用）。
 * 与上一次校准点的原始电压相差 ≥ APP_BAT_CAL_MIN_SPAN_MV 时两点求增益和偏移，否则只修正偏移。 */
esp_err_t battery_calibrate(uint16_t ref_mv, battery_reading_t *result);

/* 清除本机校准，恢复增益 1、偏移 0 */
esp_err_t battery_calibration_reset(void);
