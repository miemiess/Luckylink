/*
 * 下行留言收件箱（开发规范 6.4、10 节）。
 *
 *  - 独立的 inbox 分区按 64 KiB 块分配，一条留言占若干块，不要求物理连续；
 *  - 索引（ID、大小、CRC、状态、块列表）存 NVS；接收中留言的已确认偏移单独保存；
 *  - 状态：RECEIVING → UNPLAYED → PLAYED；同时最多一条 RECEIVING，掉电后可续传；
 *  - 空间不足时按 ID 从小到大回收 PLAYED 留言，从不自动删除 UNPLAYED / RECEIVING；
 *  - 删除或回收的留言保留 8 个墓碑，用于幂等回答重复的 MSG_COMMIT；
 *  - 块在写入前才擦除（每块约数百毫秒），不做一次性的长时间擦除。
 *
 * 写操作只由业务控制器调用；读操作（播放）可在播放任务中进行。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "ll_protocol.h"

#define INBOX_MAX_MSGS      8
#define INBOX_TOMBSTONES    8

typedef struct {
    uint32_t id;
    uint32_t size;
    uint32_t crc32;
    ll_msg_state_t state;
    uint32_t received;      /* RECEIVING：已持久化的连续字节数；其他状态等于 size */
} inbox_msg_t;

typedef struct {
    ll_status_t status;
    uint32_t resume_offset; /* 续传起点（新留言为 0） */
    bool already_stored;    /* 该留言已完整保存，只需补发 MSG_STORED */
    uint32_t evicted;       /* 为腾空间回收的已播放留言条数 */
} inbox_begin_result_t;

esp_err_t inbox_store_init(void);

/* 可用于留言的总字节数（写入 INFO） */
uint32_t inbox_store_capacity(void);

/* 按 ID 升序列出全部留言，返回条数 */
size_t inbox_store_list(inbox_msg_t *out, size_t max);
bool inbox_store_find(uint32_t id, inbox_msg_t *out);
uint8_t inbox_store_unplayed_count(void);
/* ID 最小的未播放留言 / ID 最大的已播放留言 */
bool inbox_store_next_unplayed(inbox_msg_t *out);
bool inbox_store_latest_played(inbox_msg_t *out);
/* 当前接收中的留言 */
bool inbox_store_receiving(inbox_msg_t *out);

/* MSG_BEGIN：检查参数、回收空间、分配块（规范 10.2 第 2 步） */
inbox_begin_result_t inbox_store_begin(uint32_t id, uint32_t size, uint32_t crc32);

/* 确保 offset 所在的块已擦除（新留言开始和续传前调用，可能阻塞数百毫秒） */
esp_err_t inbox_store_prepare(uint32_t id, uint32_t offset);

/* 把 offset 处的数据写入 Flash。必要时先擦除下一个块。不更新已确认偏移 */
esp_err_t inbox_store_write(uint32_t id, uint32_t offset, const void *data, size_t len);

/* 持久化接收中留言的连续偏移（发 RX_ACK 之前调用） */
esp_err_t inbox_store_set_received(uint32_t id, uint32_t received);

/* MSG_COMMIT：读回校验 CRC。通过后状态变为 UNPLAYED */
ll_status_t inbox_store_commit(uint32_t id, uint32_t size, uint32_t crc32);

/* MSG_ABORT：删除接收中的留言 */
ll_status_t inbox_store_abort(uint32_t id);

/* MSG_DELETE：id 为 0 时删除全部已播放留言。*deleted 返回删除条数 */
ll_status_t inbox_store_delete(uint32_t id, uint32_t *deleted);

/* 标记已播放 / 未播放（SET_UNREAD 和实际播放时调用） */
ll_status_t inbox_store_set_played(uint32_t id, bool played);

/* 读留言的 PCM 数据（播放用） */
esp_err_t inbox_store_read(uint32_t id, uint32_t offset, void *buffer, size_t len);

/* 已见过的最大留言 ID（调试命令生成测试留言时使用） */
uint32_t inbox_store_max_id(void);

/* 恢复出厂：清空全部留言、墓碑和已见最大 ID */
esp_err_t inbox_store_reset(void);
