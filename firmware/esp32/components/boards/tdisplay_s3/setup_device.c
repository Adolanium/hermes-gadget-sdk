// SPDX-License-Identifier: MIT
// Panel commands from Xinyuan-LilyGO's factory example at ec889e789b3cf093412689a143f7f37b42b56af7.
// Copyright (c) 2022 Xinyuan-LilyGO. See LICENSES/LilyGO-MIT.txt and NOTICE.

#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"

#include "dev_display_lcd.h"
#include "esp_board_manager.h"

typedef struct {
    esp_lcd_panel_io_handle_t io;
    esp_err_t (*init)(esp_lcd_panel_t *);
    esp_err_t (*del)(esp_lcd_panel_t *);
} st7789v_context_t;

static const uint8_t s_vendor_init[][15] = {
    {0x11},
    {0x3A, 0x05},
    {0xB2, 0x0B, 0x0B, 0x00, 0x33, 0x33},
    {0xB7, 0x75},
    {0xBB, 0x28},
    {0xC0, 0x2C},
    {0xC2, 0x01},
    {0xC3, 0x1F},
    {0xC6, 0x13},
    {0xD0, 0xA7},
    {0xD0, 0xA4, 0xA1},
    {0xD6, 0xA1},
    {0xE0, 0xF0, 0x05, 0x0A, 0x06, 0x06, 0x03, 0x2B, 0x32, 0x43, 0x36, 0x11, 0x10, 0x2B, 0x32},
    {0xE1, 0xF0, 0x08, 0x0C, 0x0B, 0x09, 0x24, 0x2B, 0x22, 0x43, 0x38, 0x15, 0x16, 0x2F, 0x37},
};
static const uint8_t s_vendor_init_len[] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 1, 2, 1, 14, 14};

static esp_err_t st7789v_init(esp_lcd_panel_t *panel)
{
    const st7789v_context_t *context = panel->user_data;
    esp_err_t ret = context->init(panel);
    if (ret != ESP_OK) {
        return ret;
    }

    // The factory power and gamma registers follow the driver's base init.
    for (size_t i = 0; i < sizeof(s_vendor_init_len); ++i) {
        const uint8_t size = s_vendor_init_len[i];
        ret = esp_lcd_panel_io_tx_param(context->io, s_vendor_init[i][0],
                                        size ? &s_vendor_init[i][1] : NULL, size);
        if (ret != ESP_OK) {
            return ret;
        }
        if (i == 0) {
            vTaskDelay(pdMS_TO_TICKS(120) + 1);
        }
    }

    // The 170x320 glass occupies a window offset by 35 rows in landscape.
    return esp_lcd_panel_set_gap(panel, 0, 35);
}

static esp_err_t st7789v_delete(esp_lcd_panel_t *panel)
{
    st7789v_context_t *context = panel->user_data;
    esp_err_t ret = context->del(panel);
    if (ret == ESP_OK) {
        free(context);
    }
    return ret;
}

__attribute__((weak)) esp_err_t lcd_panel_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config, esp_lcd_panel_handle_t *panel)
{
    void *device_config = NULL;
    esp_err_t ret = esp_board_manager_get_device_config("display_lcd", &device_config);
    if (ret != ESP_OK) {
        return ret;
    }
    const dev_display_lcd_config_t *lcd = device_config;
    ret = gpio_set_level(lcd->sub_cfg.i80.bus_config.wr_gpio_num, 1);
    if (ret != ESP_OK) {
        return ret;
    }

    st7789v_context_t *context = calloc(1, sizeof(*context));
    if (context == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ret = esp_lcd_new_panel_st7789(io, config, panel);
    if (ret != ESP_OK) {
        free(context);
        return ret;
    }

    context->io = io;
    context->init = (*panel)->init;
    context->del = (*panel)->del;
    (*panel)->user_data = context;
    (*panel)->init = st7789v_init;
    (*panel)->del = st7789v_delete;
    return ESP_OK;
}
