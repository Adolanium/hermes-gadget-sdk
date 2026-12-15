/* SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors */
/* SPDX-License-Identifier: MIT */

#include "esp_lcd_spd2010.h"
#include "esp_lcd_touch_spd2010.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_ops.h"

static esp_err_t (*spd2010_init)(esp_lcd_panel_t *panel);

static esp_err_t lcd146_init(esp_lcd_panel_t *panel)
{
    esp_err_t err = spd2010_init(panel);
    // The legacy SpiDisplay sends INVOFF before applying orientation.
    return err == ESP_OK ? esp_lcd_panel_invert_color(panel, false) : err;
}

static esp_err_t lcd146_swap_xy(esp_lcd_panel_t *panel, bool swap)
{
    (void)panel;
    return swap ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *out)
{
    const spd2010_vendor_config_t vendor = {
        .flags = {.use_qspi_interface = 1},
    };
    esp_lcd_panel_dev_config_t panel = *config;
    panel.vendor_config = (void *)&vendor;
    esp_err_t err = esp_lcd_new_panel_spd2010(io, &panel, out);
    if (err == ESP_OK) {
        spd2010_init = (*out)->init;
        (*out)->init = lcd146_init;
        (*out)->swap_xy = lcd146_swap_xy;
    }
    return err;
}

esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_touch_config_t *config,
                                   esp_lcd_touch_handle_t *out)
{
    return esp_lcd_touch_new_i2c_spd2010(io, config, out);
}
