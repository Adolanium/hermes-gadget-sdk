// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "gen_board_device_custom.h"
#include "periph_gpio.h"

typedef struct {
    const char *reset_name;
    const char *irq_name;
} hg_bmgr_touch_reset_t;

static int hg_bmgr_touch_reset_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_touch_reset_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_touch_reset_config_t *config = cfg;
    hg_bmgr_touch_reset_t *reset = calloc(1, sizeof(*reset));
    if (!reset) {
        return ESP_ERR_NO_MEM;
    }
    void *gpio = NULL;
    esp_err_t err = esp_board_periph_ref_handle(config->peripheral_name, &gpio);
    if (err != ESP_OK) {
        free(reset);
        return err;
    }
    reset->reset_name = config->peripheral_name;
    const periph_gpio_handle_t *pin = gpio;
    /* Release reset before the stock LCD touch wrapper probes its I2C address. */
    err = gpio_set_level(pin->gpio_num, 0);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(config->hold_ms) + 1);
        err = gpio_set_level(pin->gpio_num, 1);
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(config->settle_ms) + 1);
        if (config->irq_periph[0]) {
            err = esp_board_periph_ref_handle(config->irq_periph, &gpio);
            if (err == ESP_OK) {
                reset->irq_name = config->irq_periph;
            }
        }
    }
    if (err != ESP_OK) {
        esp_board_periph_unref_handle(reset->reset_name);
        free(reset);
        return err;
    }
    *out = reset;
    return ESP_OK;
}

static int hg_bmgr_touch_reset_deinit(void *handle)
{
    hg_bmgr_touch_reset_t *reset = handle;
    if (reset->irq_name) {
        esp_err_t err = esp_board_periph_unref_handle(reset->irq_name);
        if (err != ESP_OK) {
            return err;
        }
        reset->irq_name = NULL;
    }
    esp_err_t err = esp_board_periph_unref_handle(reset->reset_name);
    if (err == ESP_OK) {
        free(reset);
    }
    return err;
}

CUSTOM_DEVICE_IMPLEMENT(touch_reset, hg_bmgr_touch_reset_init, hg_bmgr_touch_reset_deinit);

#if __has_include("esp_lcd_sh8601.h")
#include "esp_lcd_sh8601.h"

// Register values from Hermes main/panel_sh8601.hpp, sourced from the Waveshare
// 08_LVGL_Test demo. See NOTICE for the pinned demo archive.
static const sh8601_lcd_init_cmd_t kSh8601PanelInit[] = {
    {0xF0, "\x28", 1, 0},
    {0xF2, "\x28", 1, 0},
    {0x73, "\xF0", 1, 0},
    {0x7C, "\xD1", 1, 0},
    {0x83, "\xE0", 1, 0},
    {0x84, "\x61", 1, 0},
    {0xF2, "\x82", 1, 0},
    {0xF0, "\x00", 1, 0},
    {0xF0, "\x01", 1, 0},
    {0xF1, "\x01", 1, 0},
    {0xB0, "\x56", 1, 0},
    {0xB1, "\x4D", 1, 0},
    {0xB2, "\x24", 1, 0},
    {0xB4, "\x87", 1, 0},
    {0xB5, "\x44", 1, 0},
    {0xB6, "\x8B", 1, 0},
    {0xB7, "\x40", 1, 0},
    {0xB8, "\x86", 1, 0},
    {0xBA, "\x00", 1, 0},
    {0xBB, "\x08", 1, 0},
    {0xBC, "\x08", 1, 0},
    {0xBD, "\x00", 1, 0},
    {0xC0, "\x80", 1, 0},
    {0xC1, "\x10", 1, 0},
    {0xC2, "\x37", 1, 0},
    {0xC3, "\x80", 1, 0},
    {0xC4, "\x10", 1, 0},
    {0xC5, "\x37", 1, 0},
    {0xC6, "\xA9", 1, 0},
    {0xC7, "\x41", 1, 0},
    {0xC8, "\x01", 1, 0},
    {0xC9, "\xA9", 1, 0},
    {0xCA, "\x41", 1, 0},
    {0xCB, "\x01", 1, 0},
    {0xD0, "\x91", 1, 0},
    {0xD1, "\x68", 1, 0},
    {0xD2, "\x68", 1, 0},
    {0xF5, "\x00\xA5", 2, 0},
    {0xDD, "\x4F", 1, 0},
    {0xDE, "\x4F", 1, 0},
    {0xF1, "\x10", 1, 0},
    {0xF0, "\x00", 1, 0},
    {0xF0, "\x02", 1, 0},
    {0xE0, "\xF0\x0A\x10\x09\x09\x36\x35\x33\x4A\x29\x15\x15\x2E\x34", 14, 0},
    {0xE1, "\xF0\x0A\x0F\x08\x08\x05\x34\x33\x4A\x39\x15\x15\x2D\x33", 14, 0},
    {0xF0, "\x10", 1, 0},
    {0xF3, "\x10", 1, 0},
    {0xE0, "\x07", 1, 0},
    {0xE1, "\x00", 1, 0},
    {0xE2, "\x00", 1, 0},
    {0xE3, "\x00", 1, 0},
    {0xE4, "\xE0", 1, 0},
    {0xE5, "\x06", 1, 0},
    {0xE6, "\x21", 1, 0},
    {0xE7, "\x01", 1, 0},
    {0xE8, "\x05", 1, 0},
    {0xE9, "\x02", 1, 0},
    {0xEA, "\xDA", 1, 0},
    {0xEB, "\x00", 1, 0},
    {0xEC, "\x00", 1, 0},
    {0xED, "\x0F", 1, 0},
    {0xEE, "\x00", 1, 0},
    {0xEF, "\x00", 1, 0},
    {0xF8, "\x00", 1, 0},
    {0xF9, "\x00", 1, 0},
    {0xFA, "\x00", 1, 0},
    {0xFB, "\x00", 1, 0},
    {0xFC, "\x00", 1, 0},
    {0xFD, "\x00", 1, 0},
    {0xFE, "\x00", 1, 0},
    {0xFF, "\x00", 1, 0},
    {0x60, "\x40", 1, 0},
    {0x61, "\x04", 1, 0},
    {0x62, "\x00", 1, 0},
    {0x63, "\x42", 1, 0},
    {0x64, "\xD9", 1, 0},
    {0x65, "\x00", 1, 0},
    {0x66, "\x00", 1, 0},
    {0x67, "\x00", 1, 0},
    {0x68, "\x00", 1, 0},
    {0x69, "\x00", 1, 0},
    {0x6A, "\x00", 1, 0},
    {0x6B, "\x00", 1, 0},
    {0x70, "\x40", 1, 0},
    {0x71, "\x03", 1, 0},
    {0x72, "\x00", 1, 0},
    {0x73, "\x42", 1, 0},
    {0x74, "\xD8", 1, 0},
    {0x75, "\x00", 1, 0},
    {0x76, "\x00", 1, 0},
    {0x77, "\x00", 1, 0},
    {0x78, "\x00", 1, 0},
    {0x79, "\x00", 1, 0},
    {0x7A, "\x00", 1, 0},
    {0x7B, "\x00", 1, 0},
    {0x80, "\x48", 1, 0},
    {0x81, "\x00", 1, 0},
    {0x82, "\x06", 1, 0},
    {0x83, "\x02", 1, 0},
    {0x84, "\xD6", 1, 0},
    {0x85, "\x04", 1, 0},
    {0x86, "\x00", 1, 0},
    {0x87, "\x00", 1, 0},
    {0x88, "\x48", 1, 0},
    {0x89, "\x00", 1, 0},
    {0x8A, "\x08", 1, 0},
    {0x8B, "\x02", 1, 0},
    {0x8C, "\xD8", 1, 0},
    {0x8D, "\x04", 1, 0},
    {0x8E, "\x00", 1, 0},
    {0x8F, "\x00", 1, 0},
    {0x90, "\x48", 1, 0},
    {0x91, "\x00", 1, 0},
    {0x92, "\x0A", 1, 0},
    {0x93, "\x02", 1, 0},
    {0x94, "\xDA", 1, 0},
    {0x95, "\x04", 1, 0},
    {0x96, "\x00", 1, 0},
    {0x97, "\x00", 1, 0},
    {0x98, "\x48", 1, 0},
    {0x99, "\x00", 1, 0},
    {0x9A, "\x0C", 1, 0},
    {0x9B, "\x02", 1, 0},
    {0x9C, "\xDC", 1, 0},
    {0x9D, "\x04", 1, 0},
    {0x9E, "\x00", 1, 0},
    {0x9F, "\x00", 1, 0},
    {0xA0, "\x48", 1, 0},
    {0xA1, "\x00", 1, 0},
    {0xA2, "\x05", 1, 0},
    {0xA3, "\x02", 1, 0},
    {0xA4, "\xD5", 1, 0},
    {0xA5, "\x04", 1, 0},
    {0xA6, "\x00", 1, 0},
    {0xA7, "\x00", 1, 0},
    {0xA8, "\x48", 1, 0},
    {0xA9, "\x00", 1, 0},
    {0xAA, "\x07", 1, 0},
    {0xAB, "\x02", 1, 0},
    {0xAC, "\xD7", 1, 0},
    {0xAD, "\x04", 1, 0},
    {0xAE, "\x00", 1, 0},
    {0xAF, "\x00", 1, 0},
    {0xB0, "\x48", 1, 0},
    {0xB1, "\x00", 1, 0},
    {0xB2, "\x09", 1, 0},
    {0xB3, "\x02", 1, 0},
    {0xB4, "\xD9", 1, 0},
    {0xB5, "\x04", 1, 0},
    {0xB6, "\x00", 1, 0},
    {0xB7, "\x00", 1, 0},
    {0xB8, "\x48", 1, 0},
    {0xB9, "\x00", 1, 0},
    {0xBA, "\x0B", 1, 0},
    {0xBB, "\x02", 1, 0},
    {0xBC, "\xDB", 1, 0},
    {0xBD, "\x04", 1, 0},
    {0xBE, "\x00", 1, 0},
    {0xBF, "\x00", 1, 0},
    {0xC0, "\x10", 1, 0},
    {0xC1, "\x47", 1, 0},
    {0xC2, "\x56", 1, 0},
    {0xC3, "\x65", 1, 0},
    {0xC4, "\x74", 1, 0},
    {0xC5, "\x88", 1, 0},
    {0xC6, "\x99", 1, 0},
    {0xC7, "\x01", 1, 0},
    {0xC8, "\xBB", 1, 0},
    {0xC9, "\xAA", 1, 0},
    {0xD0, "\x10", 1, 0},
    {0xD1, "\x47", 1, 0},
    {0xD2, "\x56", 1, 0},
    {0xD3, "\x65", 1, 0},
    {0xD4, "\x74", 1, 0},
    {0xD5, "\x88", 1, 0},
    {0xD6, "\x99", 1, 0},
    {0xD7, "\x01", 1, 0},
    {0xD8, "\xBB", 1, 0},
    {0xD9, "\xAA", 1, 0},
    {0xF3, "\x01", 1, 0},
    {0xF0, "\x00", 1, 0},
    {0x21, "\x00", 1, 0},
    {0x11, "\x00", 1, 120},
    {0x29, "\x00", 1, 0},
    {0x36, "\x00", 1, 0},
};

__attribute__((weak)) esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                                         const esp_lcd_panel_dev_config_t *config,
                                                         esp_lcd_panel_handle_t *panel)
{
    const sh8601_vendor_config_t vendor = {
        .flags.use_qspi_interface = true,
        .init_cmds = kSh8601PanelInit,
        .init_cmds_size = sizeof(kSh8601PanelInit) / sizeof(kSh8601PanelInit[0]),
    };
    esp_lcd_panel_dev_config_t panel_config = *config;
    panel_config.vendor_config = (void *)&vendor;
    return esp_lcd_new_panel_sh8601(io, &panel_config, panel);
}
#endif
