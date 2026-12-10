/*
 * Backlight PWM helper, shared by the RGB and MIPI-DSI ports.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

esp_err_t backlight_init(void);
esp_err_t backlight_set(uint8_t percent);
