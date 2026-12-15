// SPDX-License-Identifier: MIT

#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "dev_display_lcd.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "esp_lcd_ek79007.h"
#include "esp_lcd_touch_gt911.h"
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

__attribute__((weak)) esp_err_t lcd_dsi_panel_factory_entry_t(
    esp_lcd_dsi_bus_handle_t bus, dev_display_lcd_config_t *config, dev_display_lcd_handles_t *handles)
{
    void *peripheral_config = NULL;
    esp_err_t ret = esp_board_periph_get_config(config->sub_cfg.dsi.dsi_name, &peripheral_config);
    if (ret != ESP_OK) {
        return ret;
    }
    const esp_lcd_dsi_bus_config_t *dsi = peripheral_config;
    ek79007_vendor_config_t vendor = {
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
    return esp_lcd_new_panel_ek79007(handles->io_handle, &panel, &handles->panel_handle);
}

__attribute__((weak)) esp_err_t lcd_touch_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *touch)
{
    return esp_lcd_touch_new_i2c_gt911(io, config, touch);
}

static int stc8_battery_init(void *config, int size, void **handle)
{
    if (size != sizeof(dev_custom_stc8_battery_config_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const dev_custom_stc8_battery_config_t *cfg = config;
    void *bus = NULL;
    esp_err_t ret = esp_board_periph_ref_handle(cfg->peripheral_name, &bus);
    if (ret != ESP_OK) {
        return ret;
    }

    const i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = cfg->addr,
        .scl_speed_hz = cfg->scl_speed_hz,
    };
    i2c_master_dev_handle_t battery = NULL;
    ret = i2c_master_bus_add_device(bus, &device, &battery);
    if (ret != ESP_OK) {
        esp_board_periph_unref_handle(cfg->peripheral_name);
        return ret;
    }

    *handle = battery;
    return ESP_OK;
}

static int stc8_battery_deinit(void *handle)
{
    void *config = NULL;
    esp_err_t ret = esp_board_device_get_config_by_handle(handle, &config);
    if (ret != ESP_OK) {
        return ret;
    }
    const dev_custom_stc8_battery_config_t *cfg = config;
    ret = i2c_master_bus_rm_device(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    return esp_board_periph_unref_handle(cfg->peripheral_name);
}

CUSTOM_DEVICE_IMPLEMENT(stc8_battery, stc8_battery_init, stc8_battery_deinit);
