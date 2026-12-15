// SPDX-License-Identifier: MIT

#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_ops.h"
#include "dev_display_lcd.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "esp_lcd_gc9a01.h"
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

/* Register values from main/panel_spotpear128.hpp. See NOTICE. */
static const gc9a01_lcd_init_cmd_t s_panel_tuning[] = {
    {0x62, "\x18\x0d\x71\xed\x70\x70\x18\x0f\x71\xef\x70\x70", 12, 0},
    {0x63, "\x18\x11\x71\xf1\x70\x70\x18\x13\x71\xf3\x70\x70", 12, 0},
    {0xC3, "\x1f", 1, 0},
    {0xC4, "\x1f", 1, 0},
};

static esp_err_t (*s_gc9a01_init)(esp_lcd_panel_t *panel);
static esp_lcd_panel_io_handle_t s_panel_io;

static esp_err_t panel_init(esp_lcd_panel_t *panel)
{
    esp_err_t err = s_gc9a01_init(panel);
    if (err != ESP_OK) {
        return err;
    }
    void *device_config = NULL;
    err = esp_board_device_get_config("display_lcd", &device_config);
    if (err != ESP_OK) {
        return err;
    }
    const dev_display_lcd_config_t *config = device_config;
    err = esp_lcd_panel_invert_color(panel, config->invert_color);
    if (err == ESP_OK) {
        err = esp_lcd_panel_swap_xy(panel, config->swap_xy);
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_mirror(panel, config->mirror_x, config->mirror_y);
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_disp_on_off(panel, true);
    }
    if (err != ESP_OK) {
        return err;
    }
    /* Preserve display-on before tuning and propagate failures from panel init. */
    for (size_t i = 0; i < sizeof(s_panel_tuning) / sizeof(s_panel_tuning[0]); ++i) {
        const gc9a01_lcd_init_cmd_t *cmd = &s_panel_tuning[i];
        err = esp_lcd_panel_io_tx_param(s_panel_io, cmd->cmd, cmd->data, cmd->data_bytes);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *cfg,
                                    esp_lcd_panel_handle_t *out)
{
    esp_err_t err = esp_lcd_new_panel_gc9a01(io, cfg, out);
    if (err == ESP_OK) {
        s_panel_io = io;
        s_gc9a01_init = (*out)->init;
        (*out)->init = panel_init;
    }
    return err;
}
