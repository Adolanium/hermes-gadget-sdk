// SPDX-License-Identifier: MIT AND Apache-2.0

#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"

#include "dev_display_lcd.h"
#include "esp_board_periph.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_touch_gt911.h"

// Hardware table from Waveshare's ESP32-P4-WIFI6-Touch-LCD-XC BSP 2.0.0.
// See NOTICE and LICENSES/Apache-2.0.txt.

// JD9365 800x800 panel init sequence (Waveshare ESP32-P4-WIFI6-Touch-LCD-3.4C).
// The values and their order follow Waveshare's board support package
// waveshare/esp32_p4_wifi6_touch_lcd_xc 2.0.0 (the CONFIG_BSP_LCD_TYPE_800_800_3_4_INCH
// table in esp32_p4_wifi6_touch_lcd_xc.c), Apache License 2.0; see NOTICE. Unchanged.
static const jd9365_lcd_init_cmd_t s_jd9365_init_cmds[] = {
    {0xE0, (const uint8_t[]){0x00}, 1, 0},

    {0xE1, (const uint8_t[]){0x93}, 1, 0},
    {0xE2, (const uint8_t[]){0x65}, 1, 0},
    {0xE3, (const uint8_t[]){0xF8}, 1, 0},
    {0x80, (const uint8_t[]){0x01}, 1, 0},

    {0xE0, (const uint8_t[]){0x01}, 1, 0},

    {0x00, (const uint8_t[]){0x00}, 1, 0},
    {0x01, (const uint8_t[]){0x41}, 1, 0},
    {0x03, (const uint8_t[]){0x10}, 1, 0},
    {0x04, (const uint8_t[]){0x44}, 1, 0},

    {0x17, (const uint8_t[]){0x00}, 1, 0},
    {0x18, (const uint8_t[]){0xD0}, 1, 0},
    {0x19, (const uint8_t[]){0x00}, 1, 0},
    {0x1A, (const uint8_t[]){0x00}, 1, 0},
    {0x1B, (const uint8_t[]){0xD0}, 1, 0},
    {0x1C, (const uint8_t[]){0x00}, 1, 0},

    {0x24, (const uint8_t[]){0xFE}, 1, 0},
    {0x35, (const uint8_t[]){0x26}, 1, 0},

    {0x37, (const uint8_t[]){0x09}, 1, 0},

    {0x38, (const uint8_t[]){0x04}, 1, 0},
    {0x39, (const uint8_t[]){0x08}, 1, 0},
    {0x3A, (const uint8_t[]){0x0A}, 1, 0},
    {0x3C, (const uint8_t[]){0x78}, 1, 0},
    {0x3D, (const uint8_t[]){0xFF}, 1, 0},
    {0x3E, (const uint8_t[]){0xFF}, 1, 0},
    {0x3F, (const uint8_t[]){0xFF}, 1, 0},

    {0x40, (const uint8_t[]){0x00}, 1, 0},
    {0x41, (const uint8_t[]){0x64}, 1, 0},
    {0x42, (const uint8_t[]){0xC7}, 1, 0},
    {0x43, (const uint8_t[]){0x18}, 1, 0},
    {0x44, (const uint8_t[]){0x0B}, 1, 0},
    {0x45, (const uint8_t[]){0x14}, 1, 0},

    {0x55, (const uint8_t[]){0x02}, 1, 0},
    {0x57, (const uint8_t[]){0x49}, 1, 0},
    {0x59, (const uint8_t[]){0x0A}, 1, 0},
    {0x5A, (const uint8_t[]){0x1B}, 1, 0},
    {0x5B, (const uint8_t[]){0x19}, 1, 0},

    {0x5D, (const uint8_t[]){0x7F}, 1, 0},
    {0x5E, (const uint8_t[]){0x56}, 1, 0},
    {0x5F, (const uint8_t[]){0x43}, 1, 0},
    {0x60, (const uint8_t[]){0x37}, 1, 0},
    {0x61, (const uint8_t[]){0x33}, 1, 0},
    {0x62, (const uint8_t[]){0x25}, 1, 0},
    {0x63, (const uint8_t[]){0x2A}, 1, 0},
    {0x64, (const uint8_t[]){0x16}, 1, 0},
    {0x65, (const uint8_t[]){0x30}, 1, 0},
    {0x66, (const uint8_t[]){0x2F}, 1, 0},
    {0x67, (const uint8_t[]){0x32}, 1, 0},
    {0x68, (const uint8_t[]){0x53}, 1, 0},
    {0x69, (const uint8_t[]){0x43}, 1, 0},
    {0x6A, (const uint8_t[]){0x4C}, 1, 0},
    {0x6B, (const uint8_t[]){0x40}, 1, 0},
    {0x6C, (const uint8_t[]){0x3D}, 1, 0},
    {0x6D, (const uint8_t[]){0x31}, 1, 0},
    {0x6E, (const uint8_t[]){0x20}, 1, 0},
    {0x6F, (const uint8_t[]){0x0F}, 1, 0},

    {0x70, (const uint8_t[]){0x7F}, 1, 0},
    {0x71, (const uint8_t[]){0x56}, 1, 0},
    {0x72, (const uint8_t[]){0x43}, 1, 0},
    {0x73, (const uint8_t[]){0x37}, 1, 0},
    {0x74, (const uint8_t[]){0x33}, 1, 0},
    {0x75, (const uint8_t[]){0x25}, 1, 0},
    {0x76, (const uint8_t[]){0x2A}, 1, 0},
    {0x77, (const uint8_t[]){0x16}, 1, 0},
    {0x78, (const uint8_t[]){0x30}, 1, 0},
    {0x79, (const uint8_t[]){0x2F}, 1, 0},
    {0x7A, (const uint8_t[]){0x32}, 1, 0},
    {0x7B, (const uint8_t[]){0x53}, 1, 0},
    {0x7C, (const uint8_t[]){0x43}, 1, 0},
    {0x7D, (const uint8_t[]){0x4C}, 1, 0},
    {0x7E, (const uint8_t[]){0x40}, 1, 0},
    {0x7F, (const uint8_t[]){0x3D}, 1, 0},
    {0x80, (const uint8_t[]){0x31}, 1, 0},
    {0x81, (const uint8_t[]){0x20}, 1, 0},
    {0x82, (const uint8_t[]){0x0F}, 1, 0},

    {0xE0, (const uint8_t[]){0x02}, 1, 0},
    {0x00, (const uint8_t[]){0x5F}, 1, 0},
    {0x01, (const uint8_t[]){0x5F}, 1, 0},
    {0x02, (const uint8_t[]){0x5E}, 1, 0},
    {0x03, (const uint8_t[]){0x5E}, 1, 0},
    {0x04, (const uint8_t[]){0x50}, 1, 0},
    {0x05, (const uint8_t[]){0x48}, 1, 0},
    {0x06, (const uint8_t[]){0x48}, 1, 0},
    {0x07, (const uint8_t[]){0x4A}, 1, 0},
    {0x08, (const uint8_t[]){0x4A}, 1, 0},
    {0x09, (const uint8_t[]){0x44}, 1, 0},
    {0x0A, (const uint8_t[]){0x44}, 1, 0},
    {0x0B, (const uint8_t[]){0x46}, 1, 0},
    {0x0C, (const uint8_t[]){0x46}, 1, 0},
    {0x0D, (const uint8_t[]){0x5F}, 1, 0},
    {0x0E, (const uint8_t[]){0x5F}, 1, 0},
    {0x0F, (const uint8_t[]){0x57}, 1, 0},
    {0x10, (const uint8_t[]){0x57}, 1, 0},
    {0x11, (const uint8_t[]){0x77}, 1, 0},
    {0x12, (const uint8_t[]){0x77}, 1, 0},
    {0x13, (const uint8_t[]){0x40}, 1, 0},
    {0x14, (const uint8_t[]){0x42}, 1, 0},
    {0x15, (const uint8_t[]){0x5F}, 1, 0},

    {0x16, (const uint8_t[]){0x5F}, 1, 0},
    {0x17, (const uint8_t[]){0x5F}, 1, 0},
    {0x18, (const uint8_t[]){0x5E}, 1, 0},
    {0x19, (const uint8_t[]){0x5E}, 1, 0},
    {0x1A, (const uint8_t[]){0x50}, 1, 0},
    {0x1B, (const uint8_t[]){0x49}, 1, 0},
    {0x1C, (const uint8_t[]){0x49}, 1, 0},
    {0x1D, (const uint8_t[]){0x4B}, 1, 0},
    {0x1E, (const uint8_t[]){0x4B}, 1, 0},
    {0x1F, (const uint8_t[]){0x45}, 1, 0},
    {0x20, (const uint8_t[]){0x45}, 1, 0},
    {0x21, (const uint8_t[]){0x47}, 1, 0},
    {0x22, (const uint8_t[]){0x47}, 1, 0},
    {0x23, (const uint8_t[]){0x5F}, 1, 0},
    {0x24, (const uint8_t[]){0x5F}, 1, 0},
    {0x25, (const uint8_t[]){0x57}, 1, 0},
    {0x26, (const uint8_t[]){0x57}, 1, 0},
    {0x27, (const uint8_t[]){0x77}, 1, 0},
    {0x28, (const uint8_t[]){0x77}, 1, 0},
    {0x29, (const uint8_t[]){0x41}, 1, 0},
    {0x2A, (const uint8_t[]){0x43}, 1, 0},
    {0x2B, (const uint8_t[]){0x5F}, 1, 0},

    {0x2C, (const uint8_t[]){0x1E}, 1, 0},
    {0x2D, (const uint8_t[]){0x1E}, 1, 0},
    {0x2E, (const uint8_t[]){0x1F}, 1, 0},
    {0x2F, (const uint8_t[]){0x1F}, 1, 0},
    {0x30, (const uint8_t[]){0x10}, 1, 0},
    {0x31, (const uint8_t[]){0x07}, 1, 0},
    {0x32, (const uint8_t[]){0x07}, 1, 0},
    {0x33, (const uint8_t[]){0x05}, 1, 0},
    {0x34, (const uint8_t[]){0x05}, 1, 0},
    {0x35, (const uint8_t[]){0x0B}, 1, 0},
    {0x36, (const uint8_t[]){0x0B}, 1, 0},
    {0x37, (const uint8_t[]){0x09}, 1, 0},
    {0x38, (const uint8_t[]){0x09}, 1, 0},
    {0x39, (const uint8_t[]){0x1F}, 1, 0},
    {0x3A, (const uint8_t[]){0x1F}, 1, 0},
    {0x3B, (const uint8_t[]){0x17}, 1, 0},
    {0x3C, (const uint8_t[]){0x17}, 1, 0},
    {0x3D, (const uint8_t[]){0x17}, 1, 0},
    {0x3E, (const uint8_t[]){0x17}, 1, 0},
    {0x3F, (const uint8_t[]){0x03}, 1, 0},
    {0x40, (const uint8_t[]){0x01}, 1, 0},
    {0x41, (const uint8_t[]){0x1F}, 1, 0},

    {0x42, (const uint8_t[]){0x1E}, 1, 0},
    {0x43, (const uint8_t[]){0x1E}, 1, 0},
    {0x44, (const uint8_t[]){0x1F}, 1, 0},
    {0x45, (const uint8_t[]){0x1F}, 1, 0},
    {0x46, (const uint8_t[]){0x10}, 1, 0},
    {0x47, (const uint8_t[]){0x06}, 1, 0},
    {0x48, (const uint8_t[]){0x06}, 1, 0},
    {0x49, (const uint8_t[]){0x04}, 1, 0},
    {0x4A, (const uint8_t[]){0x04}, 1, 0},
    {0x4B, (const uint8_t[]){0x0A}, 1, 0},
    {0x4C, (const uint8_t[]){0x0A}, 1, 0},
    {0x4D, (const uint8_t[]){0x08}, 1, 0},
    {0x4E, (const uint8_t[]){0x08}, 1, 0},
    {0x4F, (const uint8_t[]){0x1F}, 1, 0},
    {0x50, (const uint8_t[]){0x1F}, 1, 0},
    {0x51, (const uint8_t[]){0x17}, 1, 0},
    {0x52, (const uint8_t[]){0x17}, 1, 0},
    {0x53, (const uint8_t[]){0x17}, 1, 0},
    {0x54, (const uint8_t[]){0x17}, 1, 0},
    {0x55, (const uint8_t[]){0x02}, 1, 0},
    {0x56, (const uint8_t[]){0x00}, 1, 0},
    {0x57, (const uint8_t[]){0x1F}, 1, 0},

    {0xE0, (const uint8_t[]){0x02}, 1, 0},
    {0x58, (const uint8_t[]){0x40}, 1, 0},
    {0x59, (const uint8_t[]){0x00}, 1, 0},
    {0x5A, (const uint8_t[]){0x00}, 1, 0},
    {0x5B, (const uint8_t[]){0x30}, 1, 0},
    {0x5C, (const uint8_t[]){0x01}, 1, 0},
    {0x5D, (const uint8_t[]){0x30}, 1, 0},
    {0x5E, (const uint8_t[]){0x01}, 1, 0},
    {0x5F, (const uint8_t[]){0x02}, 1, 0},
    {0x60, (const uint8_t[]){0x30}, 1, 0},
    {0x61, (const uint8_t[]){0x03}, 1, 0},
    {0x62, (const uint8_t[]){0x04}, 1, 0},
    {0x63, (const uint8_t[]){0x04}, 1, 0},
    {0x64, (const uint8_t[]){0xA6}, 1, 0},
    {0x65, (const uint8_t[]){0x43}, 1, 0},
    {0x66, (const uint8_t[]){0x30}, 1, 0},
    {0x67, (const uint8_t[]){0x73}, 1, 0},
    {0x68, (const uint8_t[]){0x05}, 1, 0},
    {0x69, (const uint8_t[]){0x04}, 1, 0},
    {0x6A, (const uint8_t[]){0x7F}, 1, 0},
    {0x6B, (const uint8_t[]){0x08}, 1, 0},
    {0x6C, (const uint8_t[]){0x00}, 1, 0},
    {0x6D, (const uint8_t[]){0x04}, 1, 0},
    {0x6E, (const uint8_t[]){0x04}, 1, 0},
    {0x6F, (const uint8_t[]){0x88}, 1, 0},

    {0x75, (const uint8_t[]){0xD9}, 1, 0},
    {0x76, (const uint8_t[]){0x00}, 1, 0},
    {0x77, (const uint8_t[]){0x33}, 1, 0},
    {0x78, (const uint8_t[]){0x43}, 1, 0},

    {0xE0, (const uint8_t[]){0x00}, 1, 0},
    {0x11, (const uint8_t[]){0x00}, 1, 120},

    {0x29, (const uint8_t[]){0x00}, 1, 20},
    {0x35, (const uint8_t[]){0x00}, 1, 0},
};

__attribute__((weak)) esp_err_t lcd_dsi_panel_factory_entry_t(
    esp_lcd_dsi_bus_handle_t bus, dev_display_lcd_config_t *config, dev_display_lcd_handles_t *handles)
{
    void *peripheral_config = NULL;
    esp_err_t ret = esp_board_periph_get_config(config->sub_cfg.dsi.dsi_name, &peripheral_config);
    if (ret != ESP_OK) {
        return ret;
    }
    const esp_lcd_dsi_bus_config_t *dsi = peripheral_config;
    jd9365_vendor_config_t vendor = {
        .init_cmds = s_jd9365_init_cmds,
        .init_cmds_size = sizeof(s_jd9365_init_cmds) / sizeof(s_jd9365_init_cmds[0]),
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
    return esp_lcd_new_panel_jd9365(handles->io_handle, &panel, &handles->panel_handle);
}

__attribute__((weak)) esp_err_t lcd_touch_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *touch)
{
    return esp_lcd_touch_new_i2c_gt911(io, config, touch);
}
