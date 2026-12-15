// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                                         const esp_lcd_panel_dev_config_t *config,
                                                         esp_lcd_panel_handle_t *panel)
{
    esp_err_t err = esp_lcd_new_panel_st7789(io, config, panel);
    if (err != ESP_OK) {
        return err;
    }
    // The landscape window starts at column 40, row 53 in controller RAM.
    return esp_lcd_panel_set_gap(*panel, 40, 53);
}
