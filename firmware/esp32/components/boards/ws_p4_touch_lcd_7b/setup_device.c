// SPDX-License-Identifier: MIT

#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"

#include "dev_display_lcd.h"
#include "esp_board_periph.h"
#include "esp_lcd_ek79007.h"
#include "esp_lcd_touch_gt911.h"

__attribute__((weak)) esp_err_t lcd_dsi_panel_factory_entry_t(
    esp_lcd_dsi_bus_handle_t bus, dev_display_lcd_config_t *config, dev_display_lcd_handles_t *handles)
{
    void *peripheral_config = NULL;
    esp_err_t ret = esp_board_periph_get_config(config->sub_cfg.dsi.dsi_name, &peripheral_config);
    if (ret != ESP_OK) {
        return ret;
    }
    const esp_lcd_dsi_bus_config_t *dsi = peripheral_config;
    ek79007_vendor_config_t vendor = {
        .mipi_config = {
            .dsi_bus = bus,
            .dpi_config = &config->sub_cfg.dsi.dpi_config,
            .lane_num = dsi->num_data_lanes,
        },
    };
    esp_lcd_panel_dev_config_t panel = {
        .reset_gpio_num = config->sub_cfg.dsi.reset_gpio_num,
        .rgb_ele_order = config->rgb_ele_order,
        .data_endian = config->data_endian,
        .bits_per_pixel = config->bits_per_pixel,
        .flags.reset_active_high = config->sub_cfg.dsi.reset_active_high,
        .vendor_config = &vendor,
    };
    return esp_lcd_new_panel_ek79007(handles->io_handle, &panel, &handles->panel_handle);
}

__attribute__((weak)) esp_err_t lcd_touch_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *touch)
{
    return esp_lcd_touch_new_i2c_gt911(io, config, touch);
}
