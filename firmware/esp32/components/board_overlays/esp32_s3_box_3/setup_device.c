// SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
// SPDX-License-Identifier: MIT AND Apache-2.0
// ILI9342C register table from main/panel_box3.hpp. See NOTICE.

#include "driver/i2c_master.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_board_device.h"
#include "esp_board_periph.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_tt21100.h"

static const ili9341_lcd_init_cmd_t s_ili9342_init[] = {
    {0xc8, "\xff\x93\x42", 3, 0},
    {0xc0, "\x0e\x0e", 2, 0},
    {0xc5, "\xd0", 1, 0},
    {0xc1, "\x02", 1, 0},
    {0xb4, "\x02", 1, 0},
    {0xe0, "\x00\x03\x08\x06\x13\x09\x39\x39\x48\x02\x0a\x08\x17\x17\x0f", 15, 0},
    {0xe1, "\x00\x28\x29\x01\x0d\x03\x3f\x33\x52\x04\x0f\x0e\x37\x38\x0f", 15, 0},
    {0xb1, "\x00\x1b", 2, 0},
    {0x36, "\x08", 1, 0},
    {0x3a, "\x55", 1, 0},
    {0xb7, "\x06", 1, 0},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 20},
};

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *cfg,
                                    esp_lcd_panel_handle_t *out)
{
    void *handle = NULL;
    esp_err_t err = esp_board_periph_ref_handle("i2c_master", &handle);
    if (err != ESP_OK) {
        return err;
    }
    i2c_master_bus_handle_t bus = handle;
    const bool st7789 = i2c_master_probe(bus, 0x24, 50) == ESP_OK;
    const bool ili9342 = !st7789 && (i2c_master_probe(bus, 0x5D, 50) == ESP_OK ||
                                    i2c_master_probe(bus, 0x14, 50) == ESP_OK);
    err = esp_board_periph_unref_handle("i2c_master");
    if (err != ESP_OK) {
        return err;
    }
    if (st7789) {
        return esp_lcd_new_panel_st7789(io, cfg, out);
    }
    if (!ili9342) {
        return ESP_ERR_NOT_FOUND;
    }
    static const ili9341_vendor_config_t vendor = {
        .init_cmds = s_ili9342_init,
        .init_cmds_size = sizeof(s_ili9342_init) / sizeof(s_ili9342_init[0]),
    };
    esp_lcd_panel_dev_config_t panel = *cfg;
    panel.vendor_config = (void *)&vendor;
    return esp_lcd_new_panel_ili9341(io, &panel, out);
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
