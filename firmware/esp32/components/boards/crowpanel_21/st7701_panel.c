// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include "esp_lcd_st7701.h"

// Panel register values from the existing Hermes CrowPanel port.
// Source hardware reference: Elecrow RotaryScreen_2_1 at faf8ecf27ec1504b51de7dc4e15b2e7d7e87c79c.

static const uint8_t kInitPage0[] = {0x77, 0x01, 0x00, 0x00, 0x10};
static const uint8_t kInitPage1[] = {0x77, 0x01, 0x00, 0x00, 0x11};
static const uint8_t kInitPage2[] = {0x77, 0x01, 0x00, 0x00, 0x13};
static const uint8_t kInitPage3[] = {0x77, 0x01, 0x00, 0x00, 0x00};
static const uint8_t kInitC0[] = {0x3B, 0x00};
static const uint8_t kInitC1[] = {0x0B, 0x02};
static const uint8_t kInitC2[] = {0x00, 0x02};
static const uint8_t kInitC8[] = {0x10};
static const uint8_t kInitC9[] = {0x08};
static const uint8_t kInitGammaPositive[] = {0x02, 0x13, 0x1B, 0x0D, 0x10, 0x05, 0x08, 0x07, 0x07, 0x24, 0x04, 0x11, 0x0E, 0x2C, 0x33, 0x1D};
static const uint8_t kInitGammaNegative[] = {0x05, 0x13, 0x1B, 0x0D, 0x11, 0x05, 0x08, 0x07, 0x07, 0x24, 0x04, 0x11, 0x0E, 0x2C, 0x33, 0x1D};
static const uint8_t kInitB0[] = {0x5D};
static const uint8_t kInitB1[] = {0x43};
static const uint8_t kInitB2[] = {0x81};
static const uint8_t kInitB3[] = {0x80};
static const uint8_t kInitB5[] = {0x43};
static const uint8_t kInitB7[] = {0x85};
static const uint8_t kInitB8[] = {0x20};
static const uint8_t kInitC1Page1[] = {0x78};
static const uint8_t kInitC2Page1[] = {0x78};
static const uint8_t kInitD0[] = {0x88};
static const uint8_t kInitE0[] = {0x00, 0x00, 0x02};
static const uint8_t kInitE1[] = {0x03, 0xA0, 0x00, 0x00, 0x04, 0xA0, 0x00, 0x00, 0x00, 0x20, 0x20};
static const uint8_t kInitE2[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t kInitE3[] = {0x00, 0x00, 0x11, 0x00};
static const uint8_t kInitE4[] = {0x22, 0x00};
static const uint8_t kInitE5[] = {0x05, 0xEC, 0xA0, 0xA0, 0x07, 0xEE, 0xA0, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t kInitE6[] = {0x00, 0x00, 0x11, 0x00};
static const uint8_t kInitE7[] = {0x22, 0x00};
static const uint8_t kInitE8[] = {0x06, 0xED, 0xA0, 0xA0, 0x08, 0xEF, 0xA0, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t kInitEB[] = {0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0x00};
static const uint8_t kInitED[] = {0xFF, 0xFF, 0xFF, 0xBA, 0x0A, 0xBF, 0x45, 0xFF, 0xFF, 0x54, 0xFB, 0xA0, 0xAB, 0xFF, 0xFF, 0xFF};
static const uint8_t kInitEF[] = {0x10, 0x0D, 0x04, 0x08, 0x3F, 0x1F};
static const uint8_t kInitAccessControl[] = {0x08};
static const uint8_t kInitRgb666[] = {0x60};

// Elecrow Arduino_GFX st7701_type5_init_operations translated to esp_lcd command records.
static const st7701_lcd_init_cmd_t s_st7701_init_cmds[] = {
    {0xFF, kInitPage0, 5, 0},
    {0xC0, kInitC0, 2, 0}, {0xC1, kInitC1, 2, 0}, {0xC2, kInitC2, 2, 0},
    {0xCC, kInitC8, 1, 0}, {0xCD, kInitC9, 1, 0},
    {0xB0, kInitGammaPositive, 16, 0}, {0xB1, kInitGammaNegative, 16, 0},
    {0xFF, kInitPage1, 5, 0},
    {0xB0, kInitB0, 1, 0}, {0xB1, kInitB1, 1, 0}, {0xB2, kInitB2, 1, 0},
    {0xB3, kInitB3, 1, 0}, {0xB5, kInitB5, 1, 0}, {0xB7, kInitB7, 1, 0},
    {0xB8, kInitB8, 1, 0}, {0xC1, kInitC1Page1, 1, 0}, {0xC2, kInitC2Page1, 1, 0}, {0xD0, kInitD0, 1, 0},
    {0xE0, kInitE0, 3, 0}, {0xE1, kInitE1, 11, 0}, {0xE2, kInitE2, 13, 0},
    {0xE3, kInitE3, 4, 0}, {0xE4, kInitE4, 2, 0}, {0xE5, kInitE5, 16, 0},
    {0xE6, kInitE6, 4, 0}, {0xE7, kInitE7, 2, 0}, {0xE8, kInitE8, 16, 0},
    {0xEB, kInitEB, 7, 0}, {0xED, kInitED, 16, 0}, {0xEF, kInitEF, 6, 0},
    {0xFF, kInitPage2, 5, 0}, {0xEF, kInitC9, 1, 0}, {0xFF, kInitPage3, 5, 0},
    {0x36, kInitAccessControl, 1, 0}, {0x3A, kInitRgb666, 1, 0},
    {0x11, NULL, 0, 100}, {0x29, NULL, 0, 50},
};

__attribute__((weak)) esp_err_t lcd_panel_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config, esp_lcd_panel_handle_t *panel)
{
    st7701_vendor_config_t vendor = {
        .rgb_config = config->vendor_config,
        .init_cmds = s_st7701_init_cmds,
        .init_cmds_size = sizeof(s_st7701_init_cmds) / sizeof(s_st7701_init_cmds[0]),
        .flags.mirror_by_cmd = 1,
    };
    esp_lcd_panel_dev_config_t panel_config = *config;
    panel_config.vendor_config = &vendor;
    return esp_lcd_new_panel_st7701(io, &panel_config, panel);
}
