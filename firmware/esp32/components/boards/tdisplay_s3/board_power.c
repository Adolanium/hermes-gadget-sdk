// SPDX-License-Identifier: MIT
// AW9364 pulse control follows Xinyuan-LilyGO's factory example at ec889e789b3cf093412689a143f7f37b42b56af7.
// Copyright (c) 2022 Xinyuan-LilyGO. See LICENSES/LilyGO-MIT.txt and NOTICE.

#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"

#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "periph_adc.h"
#include "periph_gpio.h"

#include "gen_board_device_custom.h"

typedef struct {
    const dev_custom_lcd_backlight_config_t *config;
    gpio_num_t pin;
    int level;
} aw9364_t;

static portMUX_TYPE s_pulse_lock = portMUX_INITIALIZER_UNLOCKED;

static esp_err_t aw9364_set_percent(void *handle, uint8_t percent)
{
    aw9364_t *backlight = handle;
    const dev_custom_lcd_backlight_config_t *cfg = backlight->config;
    const int bounded = percent > 100 ? 100 : percent;
    int level = bounded * cfg->steps / 100;
    if (level == 0 && bounded > 0) {
        level = 1;
    }

    if (level == 0) {
        esp_err_t ret = gpio_set_level(backlight->pin, 0);
        if (ret == ESP_OK) {
            esp_rom_delay_us(cfg->reset_us);
            backlight->level = 0;
        }
        return ret;
    }
    if (backlight->level == 0) {
        esp_err_t ret = gpio_set_level(backlight->pin, 1);
        if (ret != ESP_OK) {
            return ret;
        }
        backlight->level = cfg->steps;
        esp_rom_delay_us(cfg->startup_us);
    }

    const int pulses = (cfg->steps + backlight->level - level) % cfg->steps;
    // A scheduler pause in the low pulse resets the pulse counter.
    esp_err_t ret = ESP_OK;
    portENTER_CRITICAL(&s_pulse_lock);
    for (int i = 0; i < pulses && ret == ESP_OK; ++i) {
        ret = gpio_set_level(backlight->pin, 0);
        if (ret == ESP_OK) {
            ret = gpio_set_level(backlight->pin, 1);
        }
    }
    portEXIT_CRITICAL(&s_pulse_lock);
    if (ret == ESP_OK) {
        backlight->level = level;
    }
    return ret;
}

DEVICE_EXTRA_FUNC_REGISTER(lcd_backlight_set_percent, aw9364_set_percent);

static int aw9364_init(void *config, int size, void **handle)
{
    if (size != sizeof(dev_custom_lcd_backlight_config_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const dev_custom_lcd_backlight_config_t *cfg = config;
    aw9364_t *backlight = calloc(1, sizeof(*backlight));
    if (backlight == NULL) {
        return ESP_ERR_NO_MEM;
    }

    void *gpio = NULL;
    esp_err_t ret = esp_board_periph_ref_handle(cfg->peripheral_name, &gpio);
    if (ret != ESP_OK) {
        free(backlight);
        return ret;
    }
    backlight->config = cfg;
    backlight->pin = ((const periph_gpio_handle_t *)gpio)->gpio_num;
    ret = aw9364_set_percent(backlight, 0);
    if (ret == ESP_OK) {
        ret = aw9364_set_percent(backlight, cfg->default_percent);
    }
    if (ret != ESP_OK) {
        esp_board_periph_unref_handle(cfg->peripheral_name);
        free(backlight);
        return ret;
    }

    *handle = backlight;
    return ESP_OK;
}

static int aw9364_deinit(void *handle)
{
    aw9364_t *backlight = handle;
    esp_err_t ret = aw9364_set_percent(backlight, 0);
    esp_err_t release_ret = esp_board_periph_unref_handle(backlight->config->peripheral_name);
    free(backlight);
    return ret != ESP_OK ? ret : release_ret;
}

CUSTOM_DEVICE_IMPLEMENT(lcd_backlight, aw9364_init, aw9364_deinit);

typedef struct {
    const dev_custom_latch_power_config_t *config;
    adc_oneshot_unit_handle_t adc;
    adc_channel_t channel;
    adc_cali_handle_t calibration;
} battery_divider_t;

static esp_err_t battery_mv(void *handle, uint16_t *millivolts)
{
    const battery_divider_t *battery = handle;
    if (battery->calibration == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    const dev_custom_latch_power_config_t *cfg = battery->config;
    int total = 0;
    for (int i = 0; i < cfg->sample_count; ++i) {
        int sample;
        esp_err_t ret = adc_oneshot_read(battery->adc, battery->channel, &sample);
        if (ret != ESP_OK) {
            return ret;
        }
        total += sample;
    }

    int mv;
    esp_err_t ret = adc_cali_raw_to_voltage(battery->calibration, total / cfg->sample_count, &mv);
    if (ret != ESP_OK) {
        return ret;
    }
    // With no battery fitted, the charger can push the divider above this threshold.
    const int battery_mv = mv * cfg->adc_divider_num / cfg->adc_divider_den;
    if (mv < 0 || battery_mv > cfg->max_battery_mv) {
        return ESP_ERR_NOT_FOUND;
    }
    *millivolts = battery_mv;
    return ESP_OK;
}

DEVICE_EXTRA_FUNC_REGISTER(latch_power_battery_mv, battery_mv);

static int battery_init(void *config, int size, void **handle)
{
    if (size != sizeof(dev_custom_latch_power_config_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const dev_custom_latch_power_config_t *cfg = config;
    void *raw_config = NULL;
    esp_err_t ret = esp_board_periph_get_config(cfg->peripheral_name, &raw_config);
    if (ret != ESP_OK) {
        return ret;
    }

    battery_divider_t *battery = calloc(1, sizeof(*battery));
    if (battery == NULL) {
        return ESP_ERR_NO_MEM;
    }
    void *adc = NULL;
    ret = esp_board_periph_ref_handle(cfg->peripheral_name, &adc);
    if (ret != ESP_OK) {
        free(battery);
        return ret;
    }

    const periph_adc_config_t *adc_config = raw_config;
    const periph_adc_oneshot_cfg_t *oneshot = &adc_config->cfg.oneshot;
    battery->config = cfg;
    battery->adc = ((const periph_adc_handle_t *)adc)->oneshot;
    battery->channel = oneshot->channel_id;
    const adc_cali_curve_fitting_config_t calibration = {
        .unit_id = oneshot->unit_cfg.unit_id,
        .chan = oneshot->channel_id,
        .atten = oneshot->chan_cfg.atten,
        .bitwidth = oneshot->chan_cfg.bitwidth,
    };
    if (adc_cali_create_scheme_curve_fitting(&calibration, &battery->calibration) != ESP_OK) {
        battery->calibration = NULL;
    }

    *handle = battery;
    return ESP_OK;
}

static int battery_deinit(void *handle)
{
    battery_divider_t *battery = handle;
    esp_err_t ret = ESP_OK;
    if (battery->calibration != NULL) {
        ret = adc_cali_delete_scheme_curve_fitting(battery->calibration);
    }
    esp_err_t release_ret = esp_board_periph_unref_handle(battery->config->peripheral_name);
    free(battery);
    return ret != ESP_OK ? ret : release_ret;
}

CUSTOM_DEVICE_IMPLEMENT(latch_power, battery_init, battery_deinit);
