#include "voices.h"

#include <stdbool.h>
#include <string.h>
#include "esp_log.h"

/* 格式见 tools/make_voices.py */
#define VOICES_MAGIC        "LLV1"
#define HEADER_BYTES        8
#define ENTRY_BYTES         8
#define BLOCK_HEADER_BYTES  4

extern const uint8_t s_blob_start[] asm("_binary_show_voices_bin_start");
extern const uint8_t s_blob_end[] asm("_binary_show_voices_bin_end");

static const char *TAG = "voices";

static const int16_t STEP_TABLE[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408,
    449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
    9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767};
static const int8_t INDEX_TABLE[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static uint32_t s_count;
static uint32_t s_block_samples;
static uint32_t s_block_bytes;

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }

static void entry(uint32_t index, uint32_t *offset, uint32_t *samples)
{
    const uint8_t *e = s_blob_start + HEADER_BYTES + index * ENTRY_BYTES;
    *offset = rd32(e);
    *samples = rd32(e + 4);
}

esp_err_t voices_init(void)
{
    s_count = 0;
    const uint32_t size = (uint32_t)(s_blob_end - s_blob_start);
    if (size < HEADER_BYTES || memcmp(s_blob_start, VOICES_MAGIC, 4) != 0) {
        ESP_LOGE(TAG, "embedded voices: bad header");
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t count = rd16(s_blob_start + 4);
    s_block_samples = rd16(s_blob_start + 6);
    s_block_bytes = BLOCK_HEADER_BYTES + s_block_samples / 2;
    if (s_block_samples == 0 || s_block_samples % 2 != 0 ||
        HEADER_BYTES + count * ENTRY_BYTES > size) {
        ESP_LOGE(TAG, "embedded voices: bad directory");
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t total_ms = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t offset, samples;
        entry(i, &offset, &samples);
        const uint32_t blocks = (samples + s_block_samples - 1) / s_block_samples;
        if (samples == 0 || offset > size || blocks * s_block_bytes > size - offset) {
            ESP_LOGE(TAG, "embedded voice #%lu out of range", (unsigned long)(i + 1));
            return ESP_ERR_INVALID_STATE;
        }
        total_ms += samples / 16;
    }
    s_count = count;
    ESP_LOGI(TAG, "%lu built-in voices, %lu.%lu s, %lu bytes", (unsigned long)count,
             (unsigned long)(total_ms / 1000), (unsigned long)(total_ms % 1000 / 100),
             (unsigned long)size);
    return ESP_OK;
}

uint32_t voices_count(void)
{
    return s_count;
}

uint32_t voices_size(uint32_t index)
{
    if (index >= s_count) return 0;
    uint32_t offset, samples;
    entry(index, &offset, &samples);
    return samples * 2;
}

/* 解码一块中 [skip, skip + n) 的样本到 out（每块从头解码，块很短，代价可忽略） */
static void decode_block(const uint8_t *block, uint32_t skip, uint32_t n, int16_t *out)
{
    int32_t pred = (int16_t)rd16(block);
    int32_t index = block[2] > 88 ? 88 : block[2];
    const uint8_t *data = block + BLOCK_HEADER_BYTES;
    const uint32_t end = skip + n;
    for (uint32_t i = 0; i < end; i++) {
        const uint8_t code = (i & 1) ? data[i / 2] >> 4 : data[i / 2] & 0x0F;
        const int32_t step = STEP_TABLE[index];
        int32_t delta = step >> 3;
        if (code & 4) delta += step;
        if (code & 2) delta += step >> 1;
        if (code & 1) delta += step >> 2;
        pred += (code & 8) ? -delta : delta;
        if (pred > 32767) pred = 32767;
        if (pred < -32768) pred = -32768;
        index += INDEX_TABLE[code & 7];
        if (index < 0) index = 0;
        if (index > 88) index = 88;
        if (i >= skip) out[i - skip] = (int16_t)pred;
    }
}

esp_err_t voices_read(uint32_t index, uint32_t offset, int16_t *out, uint32_t len)
{
    if (index >= s_count || (offset | len) & 1) return ESP_ERR_INVALID_ARG;
    uint32_t first, samples;
    entry(index, &first, &samples);
    uint32_t pos = offset / 2;
    uint32_t n = len / 2;
    if (pos > samples || n > samples - pos) return ESP_ERR_INVALID_SIZE;
    while (n > 0) {
        const uint32_t block = pos / s_block_samples;
        const uint32_t skip = pos % s_block_samples;
        uint32_t take = s_block_samples - skip;
        if (take > n) take = n;
        decode_block(s_blob_start + first + block * s_block_bytes, skip, take, out);
        out += take;
        pos += take;
        n -= take;
    }
    return ESP_OK;
}
