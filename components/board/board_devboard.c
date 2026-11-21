#include "board.h"

#include "board_config.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lcd.h"

#define XL9555_REG_INPUT    0x00    /* 0x00/0x01：输入端口 0/1 */
#define XL9555_REG_OUTPUT   0x02    /* 0x02/0x03：输出端口 0/1 */
#define XL9555_REG_CONFIG   0x06    /* 0x06/0x07：方向，1 = 输入 */
#define XL9555_TIMEOUT_MS   100

static const char *TAG = "board";

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_xl9555;
static SemaphoreHandle_t s_xl_lock;
static uint16_t s_xl_output;    /* 输出寄存器的影子值 */
static uint16_t s_xl_config;    /* 方向寄存器的影子值 */
static uint8_t s_buttons_last;

static uint16_t s_rgb_pixels[BOARD_RGB_SIM_SIZE * BOARD_RGB_SIM_SIZE];
static uint16_t s_rgb_last = 0xFFFF;
static bool s_rgb_drawn;

static esp_err_t xl9555_read16(uint8_t reg, uint16_t *value)
{
    uint8_t data[2] = {0};
    esp_err_t ret = i2c_master_transmit_receive(s_xl9555, &reg, 1, data, sizeof(data),
                                                XL9555_TIMEOUT_MS);
    if (ret == ESP_OK) *value = (uint16_t)(data[0] | (data[1] << 8));
    return ret;
}

static esp_err_t xl9555_write16(uint8_t reg, uint16_t value)
{
    const uint8_t data[3] = {reg, (uint8_t)value, (uint8_t)(value >> 8)};
    return i2c_master_transmit(s_xl9555, data, sizeof(data), XL9555_TIMEOUT_MS);
}

esp_err_t board_init(void)
{
    /* 上电后尽早让录音灯熄灭 */
    gpio_set_level(BOARD_PIN_REC_LED, !BOARD_REC_LED_ON_LEVEL);
    const gpio_config_t led_config = {
        .pin_bit_mask = 1ULL << BOARD_PIN_REC_LED,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t ret = gpio_config(&led_config);
    if (ret != ESP_OK) return ret;
    gpio_set_level(BOARD_PIN_REC_LED, !BOARD_REC_LED_ON_LEVEL);

    const gpio_config_t boot_config = {
        .pin_bit_mask = 1ULL << BOARD_PIN_BOOT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ret = gpio_config(&boot_config);
    if (ret != ESP_OK) return ret;

    s_xl_lock = xSemaphoreCreateMutex();
    if (!s_xl_lock) return ESP_ERR_NO_MEM;

    const i2c_master_bus_config_t bus_config = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_PIN_I2C_SDA,
        .scl_io_num = BOARD_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ret = i2c_new_master_bus(&bus_config, &s_i2c_bus);
    if (ret != ESP_OK) return ret;
    const i2c_device_config_t xl_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_XL9555_ADDR,
        .scl_speed_hz = BOARD_I2C_SPEED_HZ,
    };
    ret = i2c_master_bus_add_device(s_i2c_bus, &xl_config, &s_xl9555);
    if (ret != ESP_OK) return ret;

    /* 读出当前寄存器作为影子值，之后只改动用到的引脚 */
    ret = xl9555_read16(XL9555_REG_OUTPUT, &s_xl_output);
    if (ret == ESP_OK) ret = xl9555_read16(XL9555_REG_CONFIG, &s_xl_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "XL9555 not responding: %s", esp_err_to_name(ret));
        return ret;
    }
    /* 喇叭功放先关闭，播放留言时再打开 */
    ret = board_xl9555_write(BOARD_XL_SPK_EN, BOARD_XL_SPK_EN);
    if (ret != ESP_OK) ESP_LOGW(TAG, "speaker enable pin: %s", esp_err_to_name(ret));

    ret = lcd_init();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "LCD unavailable (%s), continuing without display",
                 esp_err_to_name(ret));
    }
    return ESP_OK;
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_i2c_bus;
}

esp_err_t board_xl9555_write(uint16_t mask, uint16_t levels)
{
    if (!s_xl9555) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_xl_lock, portMAX_DELAY);
    /* 先写输出锁存，再切换方向，避免引脚短暂输出旧电平 */
    const uint16_t output = (uint16_t)((s_xl_output & ~mask) | (levels & mask));
    esp_err_t ret = xl9555_write16(XL9555_REG_OUTPUT, output);
    if (ret == ESP_OK) {
        s_xl_output = output;
        const uint16_t config = (uint16_t)(s_xl_config & ~mask);
        if (config != s_xl_config) {
            ret = xl9555_write16(XL9555_REG_CONFIG, config);
            if (ret == ESP_OK) s_xl_config = config;
        }
    }
    xSemaphoreGive(s_xl_lock);
    return ret;
}

esp_err_t board_xl9555_read(uint16_t *levels)
{
    if (!s_xl9555) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_xl_lock, portMAX_DELAY);
    esp_err_t ret = xl9555_read16(XL9555_REG_INPUT, levels);
    xSemaphoreGive(s_xl_lock);
    return ret;
}

void board_rec_led_set(bool on)
{
    gpio_set_level(BOARD_PIN_REC_LED, on ? BOARD_REC_LED_ON_LEVEL : !BOARD_REC_LED_ON_LEVEL);
}

uint8_t board_buttons_read(void)
{
    uint16_t levels = 0;
    if (board_xl9555_read(&levels) == ESP_OK) {
        uint8_t buttons = 0;
        if (!(levels & BOARD_BTN_HELLO_XL_BIT)) buttons |= BOARD_BTN_HELLO;
        if (!(levels & BOARD_BTN_VOICE_XL_BIT)) buttons |= BOARD_BTN_VOICE;
        /* IO0 同时接着 XL9555 的中断输出；刚读完输入寄存器时中断已撤销，
         * 此刻的低电平才是 BOOT 键按下 */
        if (gpio_get_level(BOARD_PIN_BOOT) == 0) buttons |= BOARD_BTN_PAIR;
        s_buttons_last = buttons;
    }
    return s_buttons_last;
}

bool board_woken_by_button(void)
{
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    return cause == ESP_SLEEP_WAKEUP_EXT0 || cause == ESP_SLEEP_WAKEUP_EXT1;
}

void board_enter_deep_sleep(const char *message)
{
    board_rec_led_set(false);
    board_xl9555_write(BOARD_XL_SPK_EN, BOARD_XL_SPK_EN);   /* 喇叭功放关闭 */

    /* 开发板演示：屏幕留一句提示（睡眠期间 LCD 仍然通电，内容会保留） */
    if (message) {
        lcd_clear(LCD_BLACK);
        lcd_show_string(10, 90, message, 24, LCD_CYAN);
        lcd_show_string(10, 130, BOARD_WAKE_HINT, 16, LCD_WHITE);
    }

    /* 等按键都松开，并读一次 XL9555 输入寄存器清掉它的中断，否则会立刻被唤醒 */
    for (int i = 0; i < 500; ++i) {
        uint16_t levels = 0;
        board_xl9555_read(&levels);
        vTaskDelay(pdMS_TO_TICKS(10));
        if (gpio_get_level(BOARD_WAKE_GPIO) != BOARD_WAKE_LEVEL) break;
    }
    rtc_gpio_pullup_en(BOARD_WAKE_GPIO);
    rtc_gpio_pulldown_dis(BOARD_WAKE_GPIO);
    esp_sleep_enable_ext0_wakeup(BOARD_WAKE_GPIO, BOARD_WAKE_LEVEL);
    ESP_LOGI(TAG, "entering deep sleep, wake on GPIO%d", BOARD_WAKE_GPIO);
    vTaskDelay(pdMS_TO_TICKS(50));      /* 让日志输出完 */
    esp_deep_sleep_start();
}

void board_rgb_set(uint8_t r, uint8_t g, uint8_t b)
{
    const uint16_t color = LCD_RGB565(r, g, b);
    if (s_rgb_drawn && color == s_rgb_last) return;

    /* 圆点：内部为灯的颜色（熄灭时为深灰），外面一圈灰色边框 */
    const int size = BOARD_RGB_SIM_SIZE;
    const int center = size / 2;
    const int inner = center - 3;
    const uint16_t fill = color ? color : LCD_RGB565(24, 24, 24);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int d2 = (x - center) * (x - center) + (y - center) * (y - center);
            uint16_t pixel = LCD_BLACK;
            if (d2 <= inner * inner) {
                pixel = fill;
            } else if (d2 <= center * center) {
                pixel = LCD_GRAY;
            }
            s_rgb_pixels[y * size + x] = pixel;
        }
    }
    lcd_show_picture(BOARD_RGB_SIM_X, BOARD_RGB_SIM_Y, size, size, s_rgb_pixels);
    s_rgb_last = color;
    s_rgb_drawn = true;
}
