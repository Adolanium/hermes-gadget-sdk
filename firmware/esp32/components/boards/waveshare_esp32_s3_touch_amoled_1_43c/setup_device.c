/* SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors */
/* SPDX-License-Identifier: MIT */

#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "gen_board_device_custom.h"
#include "periph_gpio.h"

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
