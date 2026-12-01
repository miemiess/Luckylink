/*
 * 录音片段存储（开发规范第 6、9 节）。首版只有一个片段槽。
 *
 *  - PCM 数据顺序写入独立的 Flash 分区，索引（ID、长度、CRC、状态）存 NVS；
 *  - 槽的状态：CLEAN（已擦除，可录音）→ PARTIAL（录音中）→ COMPLETE（待上传）
 *    → DIRTY（待擦除）→ CLEAN；
 *  - 只有 COMPLETE 的片段才可上传；上电时发现 PARTIAL 说明录音中途掉电，直接作废；
 *  - 擦除耗时较长，放在片段交付/作废之后进行，不占用按下录音键到开始采集的时间；
 *  - APP 确认交付（COMMIT）后记入“墓碑”，保留最近 8 条，重复 COMMIT 可幂等回答。
 *
 * begin/append/finish/abort/erase 由录音任务调用，其余由业务控制器调用。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CLIP_STORE_TOMBSTONES   8

typedef struct {
    uint32_t id;
    uint32_t size;      /* PCM 字节数 */
    uint32_t crc32;     /* 覆盖全部 PCM 的 CRC32/ISO-HDLC */
} clip_info_t;

typedef enum {
    CLIP_COMMIT_OK,         /* 元数据一致，已标记交付（或此前已交付） */
    CLIP_COMMIT_MISMATCH,   /* ID 对得上但长度或 CRC 不一致 */
    CLIP_COMMIT_NOT_FOUND,
    CLIP_COMMIT_IO_ERROR,
} clip_commit_result_t;

/* 打开分区和 NVS，恢复槽状态 */
esp_err_t clip_store_init(void);

/* 槽已擦除、可以开始新录音 */
bool clip_store_ready(void);

/* 槽需要擦除（片段已交付、已作废，或首次上电） */
bool clip_store_needs_erase(void);

/* 擦除槽，阻塞直到完成（可能数秒） */
esp_err_t clip_store_erase(void);

/* 有完整、待上传的片段时返回 true 并填写 info */
bool clip_store_pending(clip_info_t *info);

/* 单个片段的最大字节数 */
uint32_t clip_store_capacity(void);

/* 分配并持久化一个新的片段 ID（递增，不回绕）。用尽返回 ESP_ERR_INVALID_SIZE */
esp_err_t clip_store_alloc_id(uint32_t *id);

/* 开始写入新片段（CLEAN -> PARTIAL） */
esp_err_t clip_store_begin(uint32_t id);

/* 追加 PCM 数据。超出容量返回 ESP_ERR_NO_MEM */
esp_err_t clip_store_append(const void *data, size_t len);

/* 提交索引（PARTIAL -> COMPLETE），返回片段信息 */
esp_err_t clip_store_finish(clip_info_t *info);

/* 作废正在写入的片段（PARTIAL -> DIRTY） */
void clip_store_abort(void);

/* 读取待上传片段的数据 */
esp_err_t clip_store_read(uint32_t offset, void *buffer, size_t len);

/* APP 确认交付：核对元数据，记入墓碑，槽转为 DIRTY */
clip_commit_result_t clip_store_commit(uint32_t id, uint32_t size, uint32_t crc32);

/* 丢弃全部内容（恢复出厂）；ID 计数不回退 */
esp_err_t clip_store_reset(void);
