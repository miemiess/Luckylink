/*
 * NVS 封装：初始化（版本不兼容或没有空页时整区擦除重建）和“写入即提交”的常用操作。
 * 写函数失败时打印日志并返回错误码；删除不存在的键视为成功。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "nvs.h"

esp_err_t bsp_nvs_init(void);

esp_err_t bsp_nvs_open(const char *name_space, nvs_handle_t *handle);

/* 读 blob：*len 进为缓冲大小、出为实际长度。键不存在返回 ESP_ERR_NVS_NOT_FOUND */
esp_err_t bsp_nvs_load(nvs_handle_t handle, const char *key, void *buffer, size_t *len);

/* 读定长 blob：长度必须正好为 len，否则返回错误 */
esp_err_t bsp_nvs_load_exact(nvs_handle_t handle, const char *key, void *buffer, size_t len);

/* 写 blob 并提交。len 为 0 时删除该键 */
esp_err_t bsp_nvs_save(nvs_handle_t handle, const char *key, const void *data, size_t len);

/* 读 u32，键不存在时返回 fallback */
uint32_t bsp_nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t fallback);

/* 写 u32 并提交 */
esp_err_t bsp_nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value);

/* 读 / 写 u8，规则同 u32 */
uint8_t bsp_nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t fallback);
esp_err_t bsp_nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value);

/* 删除键并提交（不存在也返回 ESP_OK） */
esp_err_t bsp_nvs_erase(nvs_handle_t handle, const char *key);
