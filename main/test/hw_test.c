#include "hw_test.h"

#include <math.h>
#include <string.h>
#include "app_config.h"
#include "battery.h"
#include "ble_service.h"
#include "bsp_board.h"
#include "bsp_time.h"
#include "bsp_util.h"
#include "clip_store.h"
#include "esp32s3_nvs.h"
#include "esp32s3_partition.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "indicators.h"

#define KEY_POLL_MS             5
#define QUEUE_LEN               2
#define ITEM_WAKE               0       /* 只用来唤醒任务（激活时开始读键） */

#define CHUNK                   BOARD_AUDIO_CHUNK_FRAMES        /* 20 ms */
#define TONE_AMPLITUDE          16384.0f                        /* −6 dBFS 正弦 */
#define LOOPBACK_SETTLE_MS      200     /* 放音开始后先丢掉这段，等功放和声场稳定 */
#define MIC_WINDOW_SAMPLES      (BOARD_AUDIO_SAMPLE_RATE / 10)  /* 100 ms */
#define CLIP_LEVEL              32000
#define DB_FLOOR_X100           (-12000)
#define AUDIO_IO_TIMEOUT_MS     200
#define FLASH_ERASE_WAIT_MS     15000   /* 录音槽后台擦除最多等这么久 */

#define NVS_NAMESPACE           "ll_test"
#define NVS_KEY_RESULT          "result"
#define NVS_KEY_PROBE           "probe"

static const char *TAG = "hw_test";

typedef struct {
    uint8_t item;
    uint32_t arg[3];
    uint32_t stop_gen;
} test_cmd_t;

typedef struct {
    uint32_t unix_time;
    uint32_t result;
    uint32_t failed_mask;
} saved_result_t;

static hw_test_callbacks_t s_cb;
static QueueHandle_t s_queue;
static esp32s3_power_lock_handle_t s_lock;
static nvs_handle_t s_nvs;
static bool s_nvs_ok;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_active;
static volatile bool s_busy;
static volatile uint32_t s_stop_gen;
static uint32_t s_cmd_gen;              /* 当前执行项排队时的 s_stop_gen */

static int16_t s_mic_buf[CHUNK];
static int16_t s_spk_buf[CHUNK];
static uint8_t s_flash_buf[ESP32S3_FLASH_SECTOR_SIZE];

/* ---------------- 小工具 ---------------- */

static bool aborted(void)
{
    return s_stop_gen != s_cmd_gen || !s_active;
}

/* 分段延时，期间可被中止 */
static bool wait_ms(uint32_t ms)
{
    while (ms > 0) {
        const uint32_t step = BSP_MIN(ms, 20u);
        bsp_delay_ms(step);
        ms -= step;
        if (aborted()) return false;
    }
    return true;
}

static void add(hw_test_report_t *r, uint32_t a, uint32_t b)
{
    if (r->count >= HW_TEST_MAX_FIELDS) return;
    r->field[r->count][0] = a;
    r->field[r->count][1] = b;
    r->count++;
}

static int32_t db_x100(double amplitude)
{
    if (amplitude <= 0.0) return DB_FLOOR_X100;
    const double db = 20.0 * log10(amplitude / 32768.0);
    return BSP_MAX((int32_t)lround(db * 100.0), DB_FLOOR_X100);
}

static ll_status_t esp_to_ll(esp_err_t err)
{
    switch (err) {
    case ESP_OK:                return LL_OK;
    case ESP_ERR_NOT_SUPPORTED: return LL_UNSUPPORTED;
    case ESP_ERR_INVALID_ARG:   return LL_BAD_ARGUMENT;
    case ESP_ERR_INVALID_STATE: return LL_BUSY;
    default:                    return LL_IO_ERROR;
    }
}

/* ---------------- 音频：正弦发生、麦克风统计、Goertzel ---------------- */

typedef struct {
    float phase;
    float step;
} tone_t;

static void tone_init(tone_t *t, uint32_t freq)
{
    t->phase = 0.0f;
    t->step = 2.0f * (float)M_PI * (float)freq / BOARD_AUDIO_SAMPLE_RATE;
}

static void tone_fill(tone_t *t, int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        pcm[i] = (int16_t)(TONE_AMPLITUDE * sinf(t->phase));
        t->phase += t->step;
        if (t->phase > 2.0f * (float)M_PI) t->phase -= 2.0f * (float)M_PI;
    }
}

typedef struct {
    uint32_t n;
    int64_t sum;
    double sumsq;
    int32_t peak;
    uint32_t clipped;
    uint32_t zeros;
    double win_sumsq;
    uint32_t win_n;
    double win_max_rms;
    /* Goertzel（coeff 为 0 时不计算） */
    double coeff, s1, s2;
} mic_stats_t;

static void stats_init(mic_stats_t *st, uint32_t goertzel_freq)
{
    memset(st, 0, sizeof(*st));
    if (goertzel_freq) {
        st->coeff = 2.0 * cos(2.0 * M_PI * goertzel_freq / BOARD_AUDIO_SAMPLE_RATE);
    }
}

static void stats_add(mic_stats_t *st, const int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        const int32_t x = pcm[i];
        st->sum += x;
        st->sumsq += (double)x * x;
        st->peak = BSP_MAX(st->peak, x < 0 ? -x : x);
        if (x >= CLIP_LEVEL || x <= -CLIP_LEVEL) st->clipped++;
        if (x == 0) st->zeros++;
        st->win_sumsq += (double)x * x;
        if (++st->win_n == MIC_WINDOW_SAMPLES) {
            st->win_max_rms = fmax(st->win_max_rms, sqrt(st->win_sumsq / st->win_n));
            st->win_sumsq = 0;
            st->win_n = 0;
        }
        if (st->coeff != 0.0) {
            const double s0 = x + st->coeff * st->s1 - st->s2;
            st->s2 = st->s1;
            st->s1 = s0;
        }
    }
    st->n += (uint32_t)n;
}

static double stats_dc(const mic_stats_t *st)
{
    return st->n ? (double)st->sum / st->n : 0.0;
}

/* 去掉直流后的 RMS */
static double stats_rms(const mic_stats_t *st)
{
    if (!st->n) return 0.0;
    const double mean = stats_dc(st);
    return sqrt(fmax(st->sumsq / st->n - mean * mean, 0.0));
}

/* Goertzel 估计的该频率正弦幅值 */
static double stats_tone(const mic_stats_t *st)
{
    if (!st->n || st->coeff == 0.0) return 0.0;
    const double power = st->s1 * st->s1 + st->s2 * st->s2 - st->coeff * st->s1 * st->s2;
    return 2.0 * sqrt(fmax(power, 0.0)) / st->n;
}

/* 采集 ms 毫秒并统计；tone 不为 NULL 时同时放音（喇叭须已启动）。返回是否完成 */
static ll_status_t capture(uint32_t ms, mic_stats_t *st, tone_t *tone, bool *overflow)
{
    ics43434_handle_t mic = bsp_board()->mic;
    max98357a_handle_t spk = bsp_board()->speaker;
    if (ics43434_start(mic) != ESP_OK) return LL_IO_ERROR;

    const uint32_t discard = BOARD_AUDIO_SAMPLE_RATE / 1000 *
                             (tone ? BSP_MAX(BOARD_MIC_STARTUP_DISCARD_MS, LOOPBACK_SETTLE_MS)
                                   : BOARD_MIC_STARTUP_DISCARD_MS);
    const uint32_t target = BOARD_AUDIO_SAMPLE_RATE / 1000 * ms;
    uint32_t skipped = 0;
    ll_status_t status = LL_OK;
    while (st->n < target) {
        if (aborted()) {
            status = LL_TIMEOUT;
            break;
        }
        if (tone) {
            tone_fill(tone, s_spk_buf, CHUNK);
            if (max98357a_write(spk, s_spk_buf, CHUNK, AUDIO_IO_TIMEOUT_MS) != ESP_OK) {
                status = LL_IO_ERROR;
                break;
            }
        }
        size_t got = 0;
        if (ics43434_read(mic, s_mic_buf, CHUNK, &got, AUDIO_IO_TIMEOUT_MS) != ESP_OK || got == 0) {
            status = LL_IO_ERROR;
            break;
        }
        if (skipped < discard) {
            skipped += (uint32_t)got;
            continue;
        }
        stats_add(st, s_mic_buf, BSP_MIN(got, (size_t)(target - st->n)));
    }
    if (overflow) *overflow = ics43434_overflowed(mic);
    ics43434_stop(mic);
    return status;
}

static ll_status_t speaker_start(tone_t *tone, uint8_t volume)
{
    max98357a_handle_t spk = bsp_board()->speaker;
    max98357a_set_volume(spk, volume);
    tone_fill(tone, s_spk_buf, CHUNK);
    battery_set_load(BATTERY_LOAD_TEST, true);
    if (max98357a_start(spk, s_spk_buf, CHUNK) != ESP_OK) {
        battery_set_load(BATTERY_LOAD_TEST, false);
        max98357a_set_volume(spk, BOARD_SPK_VOLUME);
        return LL_IO_ERROR;
    }
    return LL_OK;
}

static void speaker_stop(void)
{
    max98357a_handle_t spk = bsp_board()->speaker;
    max98357a_stop(spk);
    max98357a_set_volume(spk, BOARD_SPK_VOLUME);
    battery_set_load(BATTERY_LOAD_TEST, false);
}

/* 放音 ms 毫秒；mid 不为 NULL 时在放到一半时调用一次（测带载电压） */
static ll_status_t play_tone(uint32_t freq, uint32_t ms, uint8_t volume, void (*mid)(void *),
                             void *ctx)
{
    tone_t tone;
    tone_init(&tone, freq);
    ll_status_t status = speaker_start(&tone, volume);
    if (status != LL_OK) return status;
    const uint32_t chunks = BSP_MAX(ms / 20, 1u);
    for (uint32_t i = 1; i < chunks; ++i) {
        if (aborted()) {
            status = LL_TIMEOUT;
            break;
        }
        tone_fill(&tone, s_spk_buf, CHUNK);
        if (max98357a_write(bsp_board()->speaker, s_spk_buf, CHUNK, AUDIO_IO_TIMEOUT_MS) != ESP_OK) {
            status = LL_IO_ERROR;
            break;
        }
        /* DMA 里有 160 ms 缓冲，测一次电压（约 40 ms）不会断音 */
        if (mid && i == chunks / 2) mid(ctx);
    }
    speaker_stop();
    return status;
}

/* ---------------- 测试项 ---------------- */

static void load_saved(saved_result_t *out)
{
    memset(out, 0, sizeof(*out));
    if (s_nvs_ok) esp32s3_nvs_load_exact(s_nvs, NVS_KEY_RESULT, out, sizeof(*out));
}

static void test_sys_info(hw_test_report_t *r)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    bsp_ota_diag_t diag;
    bsp_ota_get_diag(&diag);
    saved_result_t saved;
    load_saved(&saved);
    add(r, diag.flash_bytes, chip.revision | ((uint32_t)chip.cores << 16));
    add(r, (uint32_t)esp_reset_reason(), bsp_time_ms());
    add(r, esp_get_free_heap_size(), esp_get_minimum_free_heap_size());
    add(r, saved.result, saved.failed_mask);
    add(r, saved.unix_time, 0);
}

static void test_partitions(hw_test_report_t *r)
{
    bsp_ota_diag_t diag;
    bsp_ota_get_diag(&diag);
    const esp_partition_t *clips =
        esp32s3_partition_find(APP_CLIP_PARTITION_SUBTYPE, APP_CLIP_PARTITION_LABEL);
    const esp_partition_t *inbox =
        esp32s3_partition_find(APP_INBOX_PARTITION_SUBTYPE, APP_INBOX_PARTITION_LABEL);
    add(r, diag.flash_bytes, (diag.pending_verify ? 1u : 0) | (diag.rollback_possible ? 2u : 0));
    add(r, diag.running_addr, diag.running_size);
    add(r, diag.target_addr, diag.target_size);
    add(r, clips ? clips->size : 0, inbox ? inbox->size : 0);
    if (!clips || !inbox || diag.running_size == 0 || diag.target_size == 0) r->status = LL_IO_ERROR;
}

static void test_nvs(hw_test_report_t *r)
{
    if (!s_nvs_ok) {
        r->status = LL_IO_ERROR;
        return;
    }
    uint8_t data[32], back[32];
    esp_fill_random(data, sizeof(data));
    const int64_t t0 = bsp_time_us();
    esp_err_t ret = esp32s3_nvs_save(s_nvs, NVS_KEY_PROBE, data, sizeof(data));
    if (ret == ESP_OK) ret = esp32s3_nvs_load_exact(s_nvs, NVS_KEY_PROBE, back, sizeof(back));
    const esp_err_t erased = esp32s3_nvs_erase(s_nvs, NVS_KEY_PROBE);
    const int64_t t1 = bsp_time_us();
    uint32_t diff = 0;
    for (size_t i = 0; i < sizeof(data); ++i) diff += data[i] != back[i];
    if (ret != ESP_OK || erased != ESP_OK) r->status = LL_IO_ERROR;
    else if (diff) r->status = LL_CRC_MISMATCH;
    add(r, ret == ESP_OK ? diff : sizeof(data), (uint32_t)(t1 - t0));
}

static uint32_t xorshift(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

static void test_flash(hw_test_report_t *r)
{
    const esp_partition_t *part =
        esp32s3_partition_find(APP_CLIP_PARTITION_SUBTYPE, APP_CLIP_PARTITION_LABEL);
    if (!part) {
        r->status = LL_IO_ERROR;
        return;
    }
    /* 最后一个扇区在录音最大长度之后，录音永远不会写到这里，测试不破坏数据 */
    const uint32_t offset = (part->size / ESP32S3_FLASH_SECTOR_SIZE - 1) * ESP32S3_FLASH_SECTOR_SIZE;
    if (offset < clip_store_capacity()) {
        r->status = LL_UNSUPPORTED;
        add(r, offset, 0);
        return;
    }
    /* 录音槽后台擦除可能整区擦除（含这个扇区），等它结束再测 */
    for (uint32_t waited = 0; clip_store_needs_erase(); waited += 100) {
        if (waited >= FLASH_ERASE_WAIT_MS || !wait_ms(100)) {
            r->status = aborted() ? LL_TIMEOUT : LL_BUSY;
            add(r, offset, 0);
            return;
        }
    }

    uint32_t seed = esp_random() | 1;
    for (size_t i = 0; i < sizeof(s_flash_buf); i += 4) {
        const uint32_t v = xorshift(&seed);
        memcpy(&s_flash_buf[i], &v, 4);
    }
    const int64_t t0 = bsp_time_us();
    esp_err_t ret = esp32s3_partition_erase(part, offset, ESP32S3_FLASH_SECTOR_SIZE);
    const int64_t t1 = bsp_time_us();
    if (ret == ESP_OK) ret = esp_partition_write(part, offset, s_flash_buf, sizeof(s_flash_buf));
    const int64_t t2 = bsp_time_us();
    uint32_t diff = 0;
    uint8_t chunk[256];
    for (size_t pos = 0; ret == ESP_OK && pos < sizeof(s_flash_buf); pos += sizeof(chunk)) {
        ret = esp_partition_read(part, offset + pos, chunk, sizeof(chunk));
        for (size_t i = 0; ret == ESP_OK && i < sizeof(chunk); ++i) {
            diff += chunk[i] != s_flash_buf[pos + i];
        }
    }
    const int64_t t3 = bsp_time_us();
    const esp_err_t cleaned = esp32s3_partition_erase(part, offset, ESP32S3_FLASH_SECTOR_SIZE);
    if (ret != ESP_OK || cleaned != ESP_OK) r->status = LL_IO_ERROR;
    else if (diff) r->status = LL_CRC_MISMATCH;
    add(r, offset, diff);
    add(r, (uint32_t)(t1 - t0), (uint32_t)(t2 - t1));
    add(r, (uint32_t)(t3 - t2), 0);
}

static void test_rssi(hw_test_report_t *r)
{
    int8_t rssi = 0;
    const esp_err_t ret = ble_service_conn_rssi(&rssi);
    if (ret != ESP_OK) r->status = LL_IO_ERROR;
    add(r, (uint32_t)(int32_t)rssi, 0);
}

static void test_rec_led(hw_test_report_t *r, uint32_t mode)
{
    add(r, mode, 0);
    if (mode < 2) {
        indicators_test_rec_led(mode == 1);
        return;
    }
    bool ok = true;
    indicators_test_rec_led(true);
    ok = wait_ms(2000);
    indicators_test_rec_led(false);
    if (ok) ok = wait_ms(500);
    for (int i = 0; ok && i < 3; ++i) {
        indicators_test_rec_led(true);
        ok = wait_ms(250);
        indicators_test_rec_led(false);
        if (ok) ok = wait_ms(250);
    }
    if (!ok) r->status = LL_TIMEOUT;
}

static void test_rgb(hw_test_report_t *r, uint32_t rgb, uint32_t hold_ms)
{
    add(r, rgb, hold_ms);
    if (!bsp_board()->rgb) {
        r->status = LL_IO_ERROR;
        return;
    }
    indicators_test_rgb((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb);
    if (hold_ms == 0) return;
    if (!wait_ms(hold_ms)) r->status = LL_TIMEOUT;
    indicators_test_rgb(0, 0, 0);
}

static void test_mic(hw_test_report_t *r, uint32_t ms)
{
    if (!bsp_board()->mic) {
        r->status = LL_IO_ERROR;
        return;
    }
    mic_stats_t st;
    stats_init(&st, 0);
    bool overflow = false;
    r->status = capture(ms, &st, NULL, &overflow);
    if (st.win_n > 0) {
        st.win_max_rms = fmax(st.win_max_rms, sqrt(st.win_sumsq / st.win_n));
    }
    add(r, (uint32_t)db_x100(stats_rms(&st)), (uint32_t)st.peak);
    add(r, (uint32_t)(int32_t)lround(stats_dc(&st)), st.clipped);
    add(r, st.zeros, st.n);
    add(r, (uint32_t)db_x100(st.win_max_rms), overflow);
}

static void test_tone(hw_test_report_t *r, uint32_t freq, uint32_t ms, uint32_t volume)
{
    add(r, freq, ms);
    if (!bsp_board()->speaker) {
        r->status = LL_IO_ERROR;
        return;
    }
    r->status = play_tone(freq, ms, volume ? (uint8_t)volume : BOARD_SPK_VOLUME, NULL, NULL);
}

static void test_loopback(hw_test_report_t *r, uint32_t freq, uint32_t ms)
{
    if (!bsp_board()->mic || !bsp_board()->speaker) {
        r->status = LL_IO_ERROR;
        return;
    }
    mic_stats_t off, on;
    stats_init(&off, freq);
    stats_init(&on, freq);
    ll_status_t status = capture(ms, &off, NULL, NULL);
    if (status == LL_OK) {
        tone_t tone;
        tone_init(&tone, freq);
        status = speaker_start(&tone, BOARD_SPK_VOLUME);
        if (status == LL_OK) {
            status = capture(ms, &on, &tone, NULL);
            speaker_stop();
        }
    }
    r->status = status;
    add(r, (uint32_t)db_x100(stats_tone(&off)), (uint32_t)db_x100(stats_tone(&on)));
    add(r, (uint32_t)db_x100(stats_rms(&off)), (uint32_t)db_x100(stats_rms(&on)));
}

static void add_battery(hw_test_report_t *r, const battery_reading_t *b)
{
    battery_status_t st;
    battery_get(&st);
    add(r, b->raw_mv, b->mv);
    add(r, (uint32_t)b->gain_e4, (uint32_t)(int32_t)b->offset_mv);
    add(r, b->calibrated, st.level);
}

static void test_battery(hw_test_report_t *r, bool calibrate, uint32_t ref_mv)
{
    if (!battery_available()) {
        r->status = LL_UNSUPPORTED;     /* 板级未开启电压读取 */
        return;
    }
    battery_reading_t b;
    const esp_err_t ret = calibrate ? battery_calibrate((uint16_t)ref_mv, &b) : battery_measure(&b);
    r->status = esp_to_ll(ret);
    add_battery(r, &b);
}

typedef struct {
    uint16_t mv;
    esp_err_t ret;
} load_probe_t;

static void probe_loaded(void *ctx)
{
    load_probe_t *probe = ctx;
    battery_reading_t b;
    probe->ret = battery_measure(&b);
    probe->mv = b.mv;
}

static void test_bat_load(hw_test_report_t *r, uint32_t ms)
{
    if (!battery_available()) {
        r->status = LL_UNSUPPORTED;
        return;
    }
    if (!bsp_board()->speaker) {
        r->status = LL_IO_ERROR;
        return;
    }
    battery_reading_t idle;
    load_probe_t loaded = {.ret = ESP_FAIL};
    esp_err_t ret = battery_measure(&idle);
    if (ret == ESP_OK) {
        r->status = play_tone(1000, ms, 100, probe_loaded, &loaded);
        if (r->status == LL_OK && loaded.ret != ESP_OK) r->status = esp_to_ll(loaded.ret);
    } else {
        r->status = esp_to_ll(ret);
    }
    add(r, idle.mv, loaded.mv);
}

static void run_item(const test_cmd_t *cmd)
{
    hw_test_report_t r = {.item = cmd->item, .status = LL_OK};
    s_cmd_gen = cmd->stop_gen;
    if (aborted()) {
        r.status = LL_TIMEOUT;
    } else {
        const uint32_t *a = cmd->arg;
        switch (cmd->item) {
        case LL_TEST_SYS_INFO:   test_sys_info(&r); break;
        case LL_TEST_PARTITIONS: test_partitions(&r); break;
        case LL_TEST_NVS:        test_nvs(&r); break;
        case LL_TEST_FLASH:      test_flash(&r); break;
        case LL_TEST_RSSI:       test_rssi(&r); break;
        case LL_TEST_REC_LED:    test_rec_led(&r, a[0]); break;
        case LL_TEST_RGB:        test_rgb(&r, a[0], a[1]); break;
        case LL_TEST_MIC:        test_mic(&r, a[0]); break;
        case LL_TEST_TONE:       test_tone(&r, a[0], a[1], a[2]); break;
        case LL_TEST_LOOPBACK:   test_loopback(&r, a[0] ? a[0] : 1000, a[1] ? a[1] : 1000); break;
        case LL_TEST_BATTERY:    test_battery(&r, false, 0); break;
        case LL_TEST_BAT_CAL:    test_battery(&r, true, a[0]); break;
        case LL_TEST_BAT_LOAD:   test_bat_load(&r, a[0] ? a[0] : 2000); break;
        default:                 r.status = LL_BAD_ARGUMENT; break;
        }
    }
    ESP_LOGI(TAG, "item %u done: status %u, %u fields", r.item, r.status, r.count);
    if (s_cb.on_report) s_cb.on_report(&r);
    s_busy = false;     /* 结果入队之后才接受下一项，保证事件顺序 */
}

/* ---------------- 读键 ---------------- */

static uint32_t read_keys(void)
{
    const uint32_t keys = esp32s3_key_read(bsp_board()->keys);
    uint32_t bits = 0;
    if (keys & BSP_BIT(BOARD_KEY_HELLO)) bits |= LL_TEST_KEY_HELLO;
    if (keys & BSP_BIT(BOARD_KEY_VOICE)) bits |= LL_TEST_KEY_VOICE;
    if (bsp_board()->boot_key && (esp32s3_key_read(bsp_board()->boot_key) & 1)) {
        bits |= LL_TEST_KEY_BOOT;
    }
    return bits;
}

static void test_task(void *arg)
{
    esp32s3_key_debounce_t debounce;
    bool keys_armed = false;
    uint32_t last_raw = 0;
    uint32_t edges = 0;

    for (;;) {
        test_cmd_t cmd;
        const TickType_t wait = s_active ? pdMS_TO_TICKS(KEY_POLL_MS) : portMAX_DELAY;
        if (xQueueReceive(s_queue, &cmd, wait) == pdTRUE && cmd.item != ITEM_WAKE) {
            run_item(&cmd);
        }
        if (!s_active) {
            keys_armed = false;
            continue;
        }
        const uint32_t raw = read_keys();
        if (!keys_armed) {
            /* 进入测试时已经按住的键不报告，必须先松开 */
            esp32s3_key_debounce_init(&debounce, raw, KEY_POLL_MS, APP_BTN_DEBOUNCE_MS);
            keys_armed = true;
            last_raw = raw;
            edges = 0;
            continue;
        }
        edges += (uint32_t)__builtin_popcount(raw ^ last_raw);
        last_raw = raw;
        const uint32_t changed = esp32s3_key_debounce_update(&debounce, raw, bsp_time_us());
        if (changed && s_cb.on_input) {
            s_cb.on_input(debounce.stable, changed, edges);
            edges = 0;
        }
    }
}

/* ---------------- 对外接口 ---------------- */

esp_err_t hw_test_init(const hw_test_callbacks_t *callbacks)
{
    s_cb = *callbacks;
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(test_cmd_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    if (esp32s3_power_lock_new("test", &s_lock) != ESP_OK) s_lock = NULL;
    s_nvs_ok = esp32s3_nvs_open(NVS_NAMESPACE, &s_nvs) == ESP_OK;
    if (xTaskCreate(test_task, "hw_test", APP_TASK_TEST_STACK, NULL, APP_TASK_TEST_PRIO, NULL) !=
        pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void hw_test_set_active(bool active)
{
    if (active == s_active) return;
    if (active) {
        indicators_set_test(true);
        if (s_lock) esp32s3_power_lock_acquire(s_lock);     /* 放音、采样期间不浅睡 */
        s_active = true;
        const test_cmd_t wake = {.item = ITEM_WAKE};
        xQueueSend(s_queue, &wake, 0);
    } else {
        s_active = false;
        s_stop_gen++;
        indicators_set_test(false);
        if (s_lock) esp32s3_power_lock_release(s_lock);
    }
    ESP_LOGI(TAG, "test mode %s", active ? "ON" : "OFF");
}

bool hw_test_active(void)
{
    return s_active;
}

static bool in_range(uint32_t v, uint32_t lo, uint32_t hi)
{
    return v >= lo && v <= hi;
}

/* 参数检查（0 表示默认值的项允许 0） */
static bool args_valid(uint8_t item, const uint32_t *a)
{
    switch (item) {
    case LL_TEST_SYS_INFO:
    case LL_TEST_PARTITIONS:
    case LL_TEST_NVS:
    case LL_TEST_FLASH:
    case LL_TEST_RSSI:
    case LL_TEST_BATTERY:
        return true;
    case LL_TEST_REC_LED:  return a[0] <= 2;
    case LL_TEST_RGB:      return a[0] <= 0xFFFFFF && a[1] <= 60000;
    case LL_TEST_MIC:      return in_range(a[0], 200, 5000);
    case LL_TEST_TONE:
        return in_range(a[0], 100, 7000) && in_range(a[1], 100, 5000) && a[2] <= 100;
    case LL_TEST_LOOPBACK:
        return (a[0] == 0 || in_range(a[0], 100, 7000)) && (a[1] == 0 || in_range(a[1], 200, 3000));
    case LL_TEST_BAT_CAL:  return in_range(a[0], APP_BAT_VALID_MIN_MV, APP_BAT_VALID_MAX_MV);
    case LL_TEST_BAT_LOAD: return a[0] == 0 || in_range(a[0], 500, 5000);
    default:               return false;
    }
}

ll_status_t hw_test_run(uint8_t item, uint32_t arg0, uint32_t arg1, uint32_t arg2)
{
    if (!s_active) return LL_NOT_READY;
    const test_cmd_t cmd = {.item = item, .arg = {arg0, arg1, arg2}, .stop_gen = s_stop_gen};
    if (item == ITEM_WAKE || !args_valid(item, cmd.arg)) return LL_BAD_ARGUMENT;

    portENTER_CRITICAL(&s_mux);
    const bool busy = s_busy;
    s_busy = true;
    portEXIT_CRITICAL(&s_mux);
    if (busy) return LL_BUSY;
    if (xQueueSend(s_queue, &cmd, 0) != pdTRUE) {
        s_busy = false;
        return LL_BUSY;
    }
    return LL_OK;
}

void hw_test_stop(void)
{
    s_stop_gen++;
    if (s_active) indicators_test_rgb(0, 0, 0);
    indicators_test_rec_led(false);
}

esp_err_t hw_test_save_result(uint32_t unix_time, uint32_t result, uint32_t failed_mask)
{
    if (!s_nvs_ok) return ESP_ERR_INVALID_STATE;
    const saved_result_t saved = {.unix_time = unix_time, .result = result,
                                  .failed_mask = failed_mask};
    return esp32s3_nvs_save(s_nvs, NVS_KEY_RESULT, &saved, sizeof(saved));
}
