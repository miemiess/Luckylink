/*
 * 数据分区工具：按标签查找、按扇区对齐擦除。读写直接用 esp_partition_read / write。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_partition.h"

#define BSP_FLASH_SECTOR_SIZE   4096

/* 查找 data 类型、指定子类型和标签的分区，找不到返回 NULL 并打印日志 */
const esp_partition_t *bsp_partition_find(uint8_t subtype, const char *label);

/* 擦除 [offset, offset + len)，len 向上对齐到扇区；offset 必须扇区对齐 */
esp_err_t bsp_partition_erase(const esp_partition_t *partition, uint32_t offset, uint32_t len);
