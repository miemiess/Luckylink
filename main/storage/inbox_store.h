/*
 * 下行留言收件箱 = 播放列表（开发规范 6.4、10 节）。
 *
 *  - 列表以挂坠为准：留言按播放顺序排列，短按播放第 1 条；新留言提交后排到末尾；
 *  - 只有完整播完的留言才删除（连同音频），停止、打断、出错、断电都保留；
 *  - 列表有版本号，每次新增、删除、调序都加 1；APP 调序时必须带上版本号；
 *  - 独立的 inbox 分区按 64 KiB 块分配，一条留言占若干块，不要求物理连续；
 *  - 索引（顺序、ID、大小、CRC、块列表）和版本号存 NVS；接收中留言的已确认偏移单独保存；
 *  - 同时最多一条接收中留言（不在播放列表里），掉电后可续传；
 *  - 挂坠不自动删除任何留言，空间或条数不够时返回 NO_SPACE；
 *  - 删除的留言保留 8 个墓碑，用于幂等回答重复的 MSG_COMMIT；
 *  - 块在写入前才擦除（每块约数百毫秒），不做一次性的长时间擦除。
 *
 * 写操作只由业务控制器调用；读操作（播放）可在播放任务中进行。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_config.h"
#include "esp_err.h"
#include "ll_protocol.h"

#define INBOX_MAX_MSGS      APP_INBOX_MAX_MSGS
#define INBOX_TOMBSTONES    8

typedef struct {
    uint32_t id;
    uint32_t size;
    uint32_t crc32;
    ll_msg_state_t state;   /* RECEIVING 或 QUEUED（PLAYING 由控制器在上报时标注） */
    uint32_t received;      /* RECEIVING：已持久化的连续字节数；QUEUED 等于 size */
    uint8_t position;       /* 在播放列表中的位置（0 起）；RECEIVING 为 0xFF */
} inbox_msg_t;

typedef struct {
    ll_status_t status;
    uint32_t resume_offset; /* 续传起点（新留言为 0） */
    bool already_stored;    /* 该留言已完整保存，只需补发 MSG_STORED */
} inbox_begin_result_t;

esp_err_t inbox_store_init(void);

/* 可用于留言的总字节数（写入 INFO） */
uint32_t inbox_store_capacity(void);

/* 播放列表版本号：每次新增、删除、调序都加 1 */
uint32_t inbox_store_version(void);

/* 按播放顺序列出全部留言，接收中的留言（如有）排在最后。返回条数 */
size_t inbox_store_list(inbox_msg_t *out, size_t max);
bool inbox_store_find(uint32_t id, inbox_msg_t *out);
/* 播放列表里的条数（不含接收中的） */
uint8_t inbox_store_queued_count(void);
/* 播放列表第 1 条 */
bool inbox_store_head(inbox_msg_t *out);
/* 当前接收中的留言 */
bool inbox_store_receiving(inbox_msg_t *out);

/* MSG_BEGIN：检查参数和空间、分配块（规范 10.2 第 2 步） */
inbox_begin_result_t inbox_store_begin(uint32_t id, uint32_t size, uint32_t crc32);

/* 确保 offset 所在的块已擦除（新留言开始和续传前调用，可能阻塞数百毫秒） */
esp_err_t inbox_store_prepare(uint32_t id, uint32_t offset);

/* 把 offset 处的数据写入 Flash。必要时先擦除下一个块。不更新已确认偏移 */
esp_err_t inbox_store_write(uint32_t id, uint32_t offset, const void *data, size_t len);

/* 持久化接收中留言的连续偏移（发 RX_ACK 之前调用） */
esp_err_t inbox_store_set_received(uint32_t id, uint32_t received);

/* MSG_COMMIT：读回校验 CRC。通过后加入播放列表末尾，版本号加 1 */
ll_status_t inbox_store_commit(uint32_t id, uint32_t size, uint32_t crc32);

/* MSG_ABORT：删除接收中的留言（不影响播放列表和版本号） */
ll_status_t inbox_store_abort(uint32_t id);

/* 删除一条留言（播完或 APP 删除）。id 为 0 时清空整个播放列表。*deleted 返回删除条数 */
ll_status_t inbox_store_delete(uint32_t id, uint32_t *deleted);

/* MSG_MOVE：把留言移到 position（0 起，超出则放到末尾）。
 * version 必须等于当前版本号，否则返回 LL_STALE_LIST */
ll_status_t inbox_store_move(uint32_t id, uint32_t position, uint32_t version);

/* 读留言的 PCM 数据（播放用） */
esp_err_t inbox_store_read(uint32_t id, uint32_t offset, void *buffer, size_t len);

/* 已见过的最大留言 ID（调试命令生成测试留言时使用） */
uint32_t inbox_store_max_id(void);

/* 恢复出厂：清空全部留言、墓碑和已见最大 ID，版本号加 1 */
esp_err_t inbox_store_reset(void);
