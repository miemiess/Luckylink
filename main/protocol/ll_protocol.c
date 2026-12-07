#include "ll_protocol.h"

#include <string.h>
#include "bsp_crc32.h"

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

bool ll_control_decode(const uint8_t *data, size_t len, ll_control_t *out)
{
    if (!data || !out || len != LL_FRAME_LEN) return false;
    out->version = data[0];
    out->opcode = data[1];
    out->tx_id = get_u16(data + 2);
    out->object_id = get_u32(data + 4);
    out->arg0 = get_u32(data + 8);
    out->arg1 = get_u32(data + 12);
    out->arg2 = get_u32(data + 16);
    return true;
}

void ll_control_encode(const ll_control_t *control, uint8_t out[LL_FRAME_LEN])
{
    out[0] = control->version;
    out[1] = control->opcode;
    put_u16(out + 2, control->tx_id);
    put_u32(out + 4, control->object_id);
    put_u32(out + 8, control->arg0);
    put_u32(out + 12, control->arg1);
    put_u32(out + 16, control->arg2);
}

void ll_event_encode(const ll_event_t *event, uint8_t out[LL_FRAME_LEN])
{
    out[0] = LL_PROTOCOL_VERSION;
    out[1] = event->type;
    out[2] = event->flags;
    out[3] = event->status;
    put_u32(out + 4, event->sequence);
    put_u32(out + 8, event->object_id);
    put_u32(out + 12, event->arg0);
    put_u32(out + 16, event->arg1);
}

size_t ll_audio_max_data(uint16_t mtu)
{
    if (mtu < 23) mtu = 23;
    size_t payload = (size_t)mtu - 3;
    if (payload > LL_NOTIFY_MAX_LEN) payload = LL_NOTIFY_MAX_LEN;
    return ((payload - LL_AUDIO_HEADER_LEN) / 2) * 2;
}

void ll_audio_header_encode(uint32_t object_id, uint32_t offset,
                            uint8_t out[LL_AUDIO_HEADER_LEN])
{
    put_u32(out, object_id);
    put_u32(out + 4, offset);
}

bool ll_audio_header_decode(const uint8_t *data, size_t len, uint32_t *object_id,
                            uint32_t *offset)
{
    if (!data || len < LL_AUDIO_HEADER_LEN) return false;
    *object_id = get_u32(data);
    *offset = get_u32(data + 4);
    return true;
}

uint32_t ll_status_bits(const ll_status_fields_t *f)
{
    return ((uint32_t)f->state & 0xFF) | ((uint32_t)f->percent << 8) |
           (((uint32_t)f->battery_level & 0x3) << 16) | ((uint32_t)f->has_clip << 18) |
           ((uint32_t)f->has_unacked_hello << 19) | ((uint32_t)f->receiving << 20) |
           ((uint32_t)f->play_enabled << 21) | ((uint32_t)f->playing << 22) |
           ((uint32_t)f->family_hello << 23) | ((uint32_t)f->queued << 24);
}

uint32_t ll_ota_progress_bits(uint8_t percent, ll_ota_phase_t phase, uint16_t next_sector)
{
    return ((uint32_t)percent & 0xFFu) | (((uint32_t)phase & 0xFFu) << 8) |
           ((uint32_t)next_sector << 16);
}

/* 编码一个 CONTROL 帧并与样例比较，再解码回来比较字段 */
static bool check_control(const ll_control_t *expect, const uint8_t sample[LL_FRAME_LEN])
{
    uint8_t frame[LL_FRAME_LEN];
    ll_control_encode(expect, frame);
    if (memcmp(frame, sample, LL_FRAME_LEN) != 0) return false;
    ll_control_t decoded;
    if (!ll_control_decode(sample, LL_FRAME_LEN, &decoded)) return false;
    return memcmp(&decoded, expect, sizeof(decoded)) == 0;
}

static bool check_event(const ll_event_t *event, const uint8_t sample[LL_FRAME_LEN])
{
    uint8_t frame[LL_FRAME_LEN];
    ll_event_encode(event, frame);
    return memcmp(frame, sample, LL_FRAME_LEN) == 0;
}

bool ll_protocol_selftest(void)
{
    /* CRC32 校验值 */
    if (bsp_crc32(0, "123456789", 9) != 0xCBF43926) return false;
    if (bsp_crc32(bsp_crc32(0, "1234", 4), "56789", 5) != 0xCBF43926) return false;

    /* ---- 上行样例 ---- */
    static const uint8_t session_hello[LL_FRAME_LEN] = {
        0x02, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_session = {.version = 2, .opcode = LL_OP_SESSION_HELLO, .tx_id = 1,
                                    .arg0 = 2};
    if (!check_control(&c_session, session_hello)) return false;

    ll_control_t control;
    if (ll_control_decode(session_hello, LL_FRAME_LEN - 1, &control)) return false;

    static const uint8_t hello_event[LL_FRAME_LEN] = {
        0x02, 0x82, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x2a, 0x00,
        0x00, 0x00, 0x40, 0xe2, 0x01, 0x00, 0xd8, 0x0e, 0x00, 0x00,
    };
    const ll_event_t e_hello = {
        .type = LL_EVT_HELLO, .sequence = 1, .object_id = 42, .arg0 = 123456, .arg1 = 3800,
    };
    if (!check_event(&e_hello, hello_event)) return false;

    static const uint8_t ack_hello[LL_FRAME_LEN] = {
        0x02, 0x03, 0x02, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_ack_hello = {.version = 2, .opcode = LL_OP_ACK_HELLO, .tx_id = 2,
                                      .object_id = 42};
    if (!check_control(&c_ack_hello, ack_hello)) return false;

    static const uint8_t audio_ack[LL_FRAME_LEN] = {
        0x02, 0x12, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x06, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_audio_ack = {.version = 2, .opcode = LL_OP_AUDIO_ACK, .tx_id = 3,
                                      .object_id = 7, .arg0 = 6};
    if (!check_control(&c_audio_ack, audio_ack)) return false;

    /* 音频包头：对象 7，偏移 0；后面 3 个样本 0、1000、-1000 */
    static const uint8_t audio_packet[14] = {
        0x07, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x00, 0xe8, 0x03, 0x18, 0xfc,
    };
    uint8_t header[LL_AUDIO_HEADER_LEN];
    ll_audio_header_encode(7, 0, header);
    if (memcmp(header, audio_packet, sizeof(header)) != 0) return false;
    uint32_t object_id = 0, offset = 1;
    if (!ll_audio_header_decode(audio_packet, sizeof(audio_packet), &object_id, &offset) ||
        object_id != 7 || offset != 0) {
        return false;
    }
    const int16_t samples[3] = {
        (int16_t)(audio_packet[8] | (audio_packet[9] << 8)),
        (int16_t)(audio_packet[10] | (audio_packet[11] << 8)),
        (int16_t)(audio_packet[12] | (audio_packet[13] << 8)),
    };
    if (samples[0] != 0 || samples[1] != 1000 || samples[2] != -1000) return false;

    /* ---- 下行样例 ---- */
    static const uint8_t app_hello[LL_FRAME_LEN] = {
        0x02, 0x21, 0x04, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_app_hello = {.version = 2, .opcode = LL_OP_APP_HELLO, .tx_id = 4,
                                      .object_id = 5};
    if (!check_control(&c_app_hello, app_hello)) return false;

    static const uint8_t msg_begin[LL_FRAME_LEN] = {
        0x02, 0x40, 0x05, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x7d,
        0x00, 0x00, 0x78, 0x56, 0x34, 0x12, 0x08, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_msg_begin = {.version = 2, .opcode = LL_OP_MSG_BEGIN, .tx_id = 5,
                                      .object_id = 3, .arg0 = 32000, .arg1 = 0x12345678,
                                      .arg2 = 8};
    if (!check_control(&c_msg_begin, msg_begin)) return false;

    static const uint8_t rx_ack[LL_FRAME_LEN] = {
        0x02, 0x8a, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x03, 0x00,
        0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_event_t e_rx_ack = {.type = LL_EVT_RX_ACK, .sequence = 7, .object_id = 3,
                                 .arg0 = 6};
    if (!check_event(&e_rx_ack, rx_ack)) return false;

    static const uint8_t set_play_mode[LL_FRAME_LEN] = {
        0x02, 0x45, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_play_mode = {.version = 2, .opcode = LL_OP_SET_PLAY_MODE,
                                      .tx_id = 6, .arg0 = 1};
    if (!check_control(&c_play_mode, set_play_mode)) return false;

    static const uint8_t msg_commit[LL_FRAME_LEN] = {
        0x02, 0x41, 0x07, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x7d,
        0x00, 0x00, 0x78, 0x56, 0x34, 0x12, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_msg_commit = {.version = 2, .opcode = LL_OP_MSG_COMMIT, .tx_id = 7,
                                       .object_id = 3, .arg0 = 32000, .arg1 = 0x12345678};
    if (!check_control(&c_msg_commit, msg_commit)) return false;

    static const uint8_t playback_started[LL_FRAME_LEN] = {
        0x02, 0x88, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x03, 0x00,
        0x00, 0x00, 0xe8, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    };
    const ll_event_t e_started = {.type = LL_EVT_PLAYBACK_STARTED, .sequence = 8,
                                  .object_id = 3, .arg0 = 1000, .arg1 = 1};
    if (!check_event(&e_started, playback_started)) return false;

    static const uint8_t ack_hello_result[LL_FRAME_LEN] = {
        0x02, 0x22, 0x08, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_ack_result = {.version = 2, .opcode = LL_OP_ACK_HELLO_RESULT,
                                       .tx_id = 8, .object_id = 5};
    if (!check_control(&c_ack_result, ack_hello_result)) return false;

    static const uint8_t hello_result[LL_FRAME_LEN] = {
        0x02, 0x8e, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x05, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x00, 0x00,
    };
    const ll_event_t e_result = {.type = LL_EVT_APP_HELLO_RESULT, .sequence = 9,
                                 .object_id = 5, .arg0 = LL_HELLO_CONFIRMED, .arg1 = 120};
    if (!check_event(&e_result, hello_result)) return false;

    static const uint8_t msg_move[LL_FRAME_LEN] = {
        0x02, 0x46, 0x09, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_move = {.version = 2, .opcode = LL_OP_MSG_MOVE, .tx_id = 9,
                                 .object_id = 3, .arg0 = 0, .arg1 = 12};
    if (!check_control(&c_move, msg_move)) return false;

    /* STATUS 位域 */
    const ll_status_fields_t fields = {
        .state = LL_STATE_IDLE, .percent = 255, .battery_level = 1, .has_clip = true,
        .play_enabled = true, .queued = 3,
    };
    if (ll_status_bits(&fields) != (1u | (255u << 8) | (1u << 16) | (1u << 18) |
                                    (1u << 21) | (3u << 24))) {
        return false;
    }

    /* 分包长度 */
    if (ll_audio_max_data(23) != 12 || ll_audio_max_data(247) != 236 ||
        ll_audio_max_data(512) != 236 || ll_audio_max_data(24) != 12) {
        return false;
    }

    /* OTA 控制与进度帧样例 */
    static const uint8_t ota_begin[LL_FRAME_LEN] = {
        0x02, 0x60, 0x0c, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x0a, 0x00, 0x26, 0x39, 0xf4, 0xcb, 0x01, 0x00, 0x00, 0x00,
    };
    const ll_control_t c_ota_begin = {
        .version = 2, .opcode = LL_OP_OTA_BEGIN, .tx_id = 12, .object_id = 100,
        .arg0 = 655360, .arg1 = 0xCBF43926, .arg2 = LL_OTA_FLAG_STRICT_VER,
    };
    if (!check_control(&c_ota_begin, ota_begin)) return false;

    static const uint8_t ota_progress[LL_FRAME_LEN] = {
        0x02, 0x91, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x64, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x32, 0x02, 0x50, 0x00,
    };
    const ll_event_t e_ota_prog = {
        .type = LL_EVT_OTA_PROGRESS, .sequence = 10, .object_id = 100, .arg0 = 327680,
        .arg1 = ll_ota_progress_bits(50, LL_OTA_PHASE_RECEIVING, 80),
    };
    if (!check_event(&e_ota_prog, ota_progress)) return false;

    return true;
}
