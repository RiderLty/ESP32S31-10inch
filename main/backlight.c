/*
 * Backlight PWM helper, shared by the RGB and MIPI-DSI ports.
 */
#include "backlight.h"

#include "board_config.h"

#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "backlight";

#define BK_MAX_DUTY ((1u << 10) - 1)

esp_err_t backlight_init(void)
{
#if PIN_LCD_BK >= 0
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LCD_BK_PWM_RES,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = LCD_BK_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "ledc timer");

    ledc_channel_config_t ch = {
        .gpio_num = PIN_LCD_BK,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = LCD_BK_LEVEL_ON ? 0 : BK_MAX_DUTY,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "ledc channel");
    ESP_LOGI(TAG, "backlight PWM on GPIO%d", PIN_LCD_BK);
#else
    ESP_LOGW(TAG, "no backlight GPIO configured (PIN_LCD_BK = -1)");
#endif
    return ESP_OK;
}

esp_err_t backlight_set(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
#if PIN_LCD_BK >= 0
    uint32_t duty = (BK_MAX_DUTY * percent) / 100;
    if (!LCD_BK_LEVEL_ON) {
        duty = BK_MAX_DUTY - duty;
    }
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty), TAG, "set duty");
    ESP_RETURN_ON_ERROR(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0), TAG, "update duty");
#endif
    return ESP_OK;
}
