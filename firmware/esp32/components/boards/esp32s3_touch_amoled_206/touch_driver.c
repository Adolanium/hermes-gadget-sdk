// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include "esp_lcd_touch_ft5x06.h"

static void hg_bmgr_touch_offset_y_8(esp_lcd_touch_handle_t tp, uint16_t *x,
    uint16_t *y, uint16_t *strength, uint8_t *count, uint8_t max_points)
{
    (void)tp;
    (void)x;
    (void)strength;
    (void)max_points;
    for (uint8_t i = 0; i < *count; ++i) {
        y[i] = y[i] > 8 ? y[i] - 8 : 0;
    }
}

esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_touch_config_t *config,
                                   esp_lcd_touch_handle_t *out)
{
    esp_lcd_touch_config_t touch_config = *config;
    touch_config.process_coordinates = hg_bmgr_touch_offset_y_8;
    return esp_lcd_touch_new_i2c_ft5x06(io, &touch_config, out);
}
