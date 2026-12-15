// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_board_entry.h"
#include "esp_lcd_touch.h"
#include "gen_board_device_custom.h"

static int hg_bmgr_codec_settle_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_codec_settle_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_codec_settle_config_t *config = cfg;
    vTaskDelay(pdMS_TO_TICKS(config->settle_ms) + 1);
    *out = cfg;
    return ESP_OK;
}

CUSTOM_DEVICE_IMPLEMENT(codec_settle, hg_bmgr_codec_settle_init, NULL);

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

/* The 8-bit command is followed by a repeated START when reading the report. */
static esp_err_t hg_bmgr_cst816_read(esp_lcd_touch_handle_t tp)
{
    hg_bmgr_raw_touch_t *touch = (hg_bmgr_raw_touch_t *)tp;
    uint8_t data[5] = {0};
    esp_err_t err = esp_lcd_panel_io_rx_param(tp->io, 0x02, data, sizeof(data));
    if (err == ESP_OK) {
        const bool down = (data[0] & 0x0f) != 0;
        const uint16_t x = ((data[1] & 0x0f) << 8) | data[2];
        const uint16_t y = ((data[3] & 0x0f) << 8) | data[4];
        if (!down || (x < tp->config.x_max && y < tp->config.y_max)) {
            touch->x = x;
            touch->y = y;
            touch->down = down;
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
        return ESP_OK;  /* Report a release even if the controller stopped responding. */
    }
    return err;
}

static esp_err_t hg_bmgr_new_touch_cst816(esp_lcd_panel_io_handle_t io,
    const esp_lcd_touch_config_t *cfg, esp_lcd_touch_handle_t *out)
{
    if (!io || !cfg || !out || !cfg->x_max || !cfg->y_max ||
            (cfg->int_gpio_num != GPIO_NUM_NC && !GPIO_IS_VALID_GPIO(cfg->int_gpio_num))) {
        return ESP_ERR_INVALID_ARG;
    }
    hg_bmgr_raw_touch_t *touch = calloc(1, sizeof(*touch));
    if (!touch) {
        return ESP_ERR_NO_MEM;
    }
    touch->base.io = io;
    touch->base.config = *cfg;
    touch->base.config.rst_gpio_num = GPIO_NUM_NC;
    touch->base.config.int_gpio_num = GPIO_NUM_NC;
    touch->base.read_data = hg_bmgr_cst816_read;
    touch->base.get_xy = hg_bmgr_touch_read_point;
    touch->base.del = hg_bmgr_touch_del;
    touch->base.set_mirror_x = hg_bmgr_touch_transforms_in_get_xy;
    touch->base.set_mirror_y = hg_bmgr_touch_transforms_in_get_xy;
    touch->base.set_swap_xy = hg_bmgr_touch_transforms_in_get_xy;

    esp_err_t err = ESP_OK;
    if (cfg->int_gpio_num != GPIO_NUM_NC) {
        const gpio_config_t pin = {
            .pin_bit_mask = UINT64_C(1) << cfg->int_gpio_num,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        err = gpio_config(&pin);
        if (err != ESP_OK) {
            goto fail;
        }
        touch->base.config.int_gpio_num = cfg->int_gpio_num;
    }

    const uint8_t awake = 0x01;
    err = esp_lcd_panel_io_tx_param(io, 0xFE, &awake, 1);
    if (err != ESP_OK) {
        goto fail;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    *out = &touch->base;
    return ESP_OK;
fail:
    hg_bmgr_touch_del(&touch->base);
    return err;
}

esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_touch_config_t *cfg,
                                    esp_lcd_touch_handle_t *out)
{
    return hg_bmgr_new_touch_cst816(io, cfg, out);
}
