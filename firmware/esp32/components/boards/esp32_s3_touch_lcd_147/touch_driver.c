// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_lcd_touch.h"

/* Raw touch reports from main/port_touch.cpp and drivers/cst816.hpp. The BMGR
 * LCD-touch device owns the I2C transport and its lifetime.
 */
typedef struct {
    esp_lcd_touch_t base;
    uint16_t x;
    uint16_t y;
    uint8_t failures;
    bool down;
} hg_bmgr_raw_touch_t;

static esp_err_t hg_bmgr_touch_del(esp_lcd_touch_handle_t tp)
{
    if (tp->config.int_gpio_num != GPIO_NUM_NC) {
        gpio_reset_pin(tp->config.int_gpio_num);
    }
    free(tp);
    return ESP_OK;
}

static bool hg_bmgr_touch_read_point(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y,
                                    uint16_t *strength, uint8_t *count, uint8_t max_points)
{
    hg_bmgr_raw_touch_t *touch = (hg_bmgr_raw_touch_t *)tp;
    *count = 0;
    if (!max_points || !touch->down) {
        return false;
    }
    const esp_lcd_touch_config_t *cfg = &tp->config;
    const uint16_t px = cfg->flags.mirror_x ? cfg->x_max - 1 - touch->x : touch->x;
    const uint16_t py = cfg->flags.mirror_y ? cfg->y_max - 1 - touch->y : touch->y;
    *x = cfg->flags.swap_xy ? py : px;
    *y = cfg->flags.swap_xy ? px : py;
    if (strength) {
        *strength = 0;
    }
    *count = 1;
    return true;
}

/* The common touch component mirrors against x_max/y_max. These controllers
 * use the last pixel (max - 1), so get_xy applies the board's transform.
 */
static esp_err_t hg_bmgr_touch_transforms_in_get_xy(esp_lcd_touch_handle_t tp, bool enabled)
{
    (void)tp;
    (void)enabled;
    return ESP_OK;
}

static esp_err_t axs5106_read_register(esp_lcd_panel_io_handle_t io, uint8_t reg, uint8_t *data, size_t length)
{
    /* The controller requires a STOP between the register select and the read. */
    esp_err_t err = esp_lcd_panel_io_tx_param(io, reg, NULL, 0);
    return err == ESP_OK ? esp_lcd_panel_io_rx_param(io, -1, data, length) : err;
}

static esp_err_t axs5106_read(esp_lcd_touch_handle_t tp)
{
    hg_bmgr_raw_touch_t *touch = (hg_bmgr_raw_touch_t *)tp;
    uint8_t data[14];
    esp_err_t err = axs5106_read_register(tp->io, 0x01, data, sizeof(data));
    if (err == ESP_OK) {
        const uint8_t points = data[1] & 0x0F;
        const bool down = points >= 1 && points <= 2;
        const uint16_t x = ((data[2] & 0x0F) << 8) | data[3];
        const uint16_t y = ((data[4] & 0x0F) << 8) | data[5];
        if (!down || (x < tp->config.x_max && y < tp->config.y_max)) {
            touch->down = down;
            touch->x = x;
            touch->y = y;
            touch->failures = 0;
            return ESP_OK;
        }
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (touch->failures < 5) {
        ++touch->failures;
    }
    if (touch->down && touch->failures == 5) {
        touch->down = false;
        return ESP_OK;
    }
    return err;
}

esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_touch_config_t *cfg,
                                    esp_lcd_touch_handle_t *out)
{
    hg_bmgr_raw_touch_t *touch = calloc(1, sizeof(*touch));
    if (!touch) {
        return ESP_ERR_NO_MEM;
    }

    touch->base.config = *cfg;
    touch->base.config.rst_gpio_num = GPIO_NUM_NC;
    touch->base.config.int_gpio_num = GPIO_NUM_NC;
    touch->base.io = io;
    touch->base.read_data = axs5106_read;
    touch->base.get_xy = hg_bmgr_touch_read_point;
    touch->base.set_mirror_x = hg_bmgr_touch_transforms_in_get_xy;
    touch->base.set_mirror_y = hg_bmgr_touch_transforms_in_get_xy;
    touch->base.set_swap_xy = hg_bmgr_touch_transforms_in_get_xy;
    touch->base.del = hg_bmgr_touch_del;

    esp_err_t err;
    uint8_t report[6];
    for (int attempt = 0; attempt < 5; ++attempt) {
        err = axs5106_read_register(io, 0x01, report, sizeof(report));
        if (err == ESP_OK) {
            *out = &touch->base;
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    hg_bmgr_touch_del(&touch->base);
    return err;
}
