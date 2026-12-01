#include "bsp_time.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

int64_t bsp_time_us(void)
{
    return esp_timer_get_time();
}

uint32_t bsp_time_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

uint32_t bsp_time_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

void bsp_delay_ms(uint32_t ms)
{
    const TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks > 0 ? ticks : 1);
}
