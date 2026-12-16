// SPDX-License-Identifier: MIT

#include "esp_lcd_panel_st7789.h"


esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *cfg,
                                    esp_lcd_panel_handle_t *out)
{
    return esp_lcd_new_panel_st7789(io, cfg, out);
}
