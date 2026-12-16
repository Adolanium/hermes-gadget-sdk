// SPDX-License-Identifier: MIT

#include "esp_board_device.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_tt21100.h"

__attribute__((weak)) esp_err_t lcd_touch_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *touch)
{
    uint16_t address = 0;
    esp_err_t ret = esp_board_device_get_i2c_effective_addr("lcd_touch", &address);
    if (ret != ESP_OK) {
        return ret;
    }
    // The legacy Box3-compatible probe tries GT911 first and TT21100 last.
    if ((address >> 1) == ESP_LCD_TOUCH_IO_I2C_TT21100_ADDRESS) {
        return esp_lcd_touch_new_i2c_tt21100(io, config, touch);
    }
    return esp_lcd_touch_new_i2c_gt911(io, config, touch);
}
