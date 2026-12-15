// SPDX-License-Identifier: MIT

#include "esp_lcd_panel_st7789.h"
#include "esp_board_device.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_tt21100.h"

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *cfg,
                                    esp_lcd_panel_handle_t *out)
{
    return esp_lcd_new_panel_st7789(io, cfg, out);
}

/* BMGR publishes the selected eight-bit address before calling the factory. */
esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_touch_config_t *cfg,
                                    esp_lcd_touch_handle_t *out)
{
    uint16_t address;
    esp_err_t err = esp_board_device_get_i2c_effective_addr("lcd_touch", &address);
    if (err != ESP_OK) {
        return err;
    }
    esp_lcd_touch_config_t touch = *cfg;
    if (address == 0x48) {
        touch.flags.mirror_x = true;
        return esp_lcd_touch_new_i2c_tt21100(io, &touch, out);
    }
    if (address == 0xBA || address == 0x28) {
        return esp_lcd_touch_new_i2c_gt911(io, &touch, out);
    }
    return ESP_ERR_NOT_SUPPORTED;
}
