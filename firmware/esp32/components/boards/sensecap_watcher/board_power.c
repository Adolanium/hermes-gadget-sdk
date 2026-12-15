// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
// PCA9535 latch and rail sequencing adapted from Hermes port_tca9554.cpp.
// The Seeed BSP and pin sources are listed in NOTICE.

#include <stdint.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "gen_board_device_custom.h"

#define HG_BMGR_I2C_TIMEOUT_MS  50

static esp_err_t hg_bmgr_i2c_add(i2c_master_bus_handle_t bus, uint8_t addr, uint32_t hz,
                                      i2c_master_dev_handle_t *device)
{
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = hz,
    };
    return i2c_master_bus_add_device(bus, &config, device);
}

static esp_err_t hg_bmgr_i2c_write_le16(i2c_master_dev_handle_t dev, uint8_t reg, uint16_t value)
{
    const uint8_t data[] = {reg, (uint8_t)value, (uint8_t)(value >> 8)};
    return i2c_master_transmit(dev, data, sizeof(data), HG_BMGR_I2C_TIMEOUT_MS);
}

static esp_err_t hg_bmgr_i2c_update_le16(i2c_master_dev_handle_t dev, uint8_t reg, uint16_t mask,
                                              uint16_t value)
{
    uint8_t data[2];
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, data, sizeof(data), HG_BMGR_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    const uint16_t old = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    const uint16_t next = (old & ~mask) | (value & mask);
    return next == old ? ESP_OK : hg_bmgr_i2c_write_le16(dev, reg, next);
}

enum {
    PCA9535_INPUT = 0x00,
    PCA9535_OUTPUT = 0x02,
    PCA9535_DIRECTION = 0x06,
};

static const char *TAG = "hg.watcher";

typedef struct {
    const dev_custom_expander_ctrl_config_t *config;
    i2c_master_dev_handle_t device;
} watcher_power_t;

static esp_err_t start_expander(const watcher_power_t *power)
{
    const dev_custom_expander_ctrl_config_t *config = power->config;
    const i2c_master_dev_handle_t dev = power->device;
    const uint16_t latch = 1U << config->latch_pin;
    const uint16_t direction = (uint16_t)config->dir_mask;
    const uint16_t output = (uint16_t)config->out_mask;

    // Port 1.2 holds battery power. Set its latch and direction before writing
    // other output levels. Preserve the unrelated bits in both registers.
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(dev, PCA9535_OUTPUT, latch, latch), TAG, "supply latch");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(dev, PCA9535_DIRECTION, latch, 0), TAG, "latch direction");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(dev, PCA9535_OUTPUT, direction, output),
                        TAG, "rail levels");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(dev, PCA9535_DIRECTION, direction, 0), TAG, "rail directions");
    vTaskDelay(pdMS_TO_TICKS(config->hold_ms) + 1);
    vTaskDelay(pdMS_TO_TICKS((uint32_t)config->settle_ms) + 1);
    return ESP_OK;
}

static int power_init(void *cfg, int cfg_size, void **handle)
{
    if (cfg == NULL || cfg_size != sizeof(dev_custom_expander_ctrl_config_t) || handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const dev_custom_expander_ctrl_config_t *config = cfg;
    if (config->latch_pin < 0 || config->latch_pin >= 16 ||
        ((uint16_t)config->dir_mask & (uint16_t)config->out_mask & (1U << config->latch_pin)) == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    watcher_power_t *power = calloc(1, sizeof(*power));
    if (power == NULL) {
        return ESP_ERR_NO_MEM;
    }
    power->config = config;
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = esp_board_periph_ref_handle(config->peripheral_name, (void **)&bus);
    if (err != ESP_OK) {
        free(power);
        return err;
    }
    err = hg_bmgr_i2c_add(bus, config->addr, config->scl_speed_hz, &power->device);
    if (err == ESP_OK) {
        err = start_expander(power);
    }
    if (err != ESP_OK) {
        if (power->device != NULL) {
            i2c_master_bus_rm_device(power->device);
        }
        esp_board_periph_unref_handle(config->peripheral_name);
        free(power);
        return err;
    }
    *handle = power;
    return ESP_OK;
}

static int power_deinit(void *handle)
{
    watcher_power_t *power = handle;
    if (power->device != NULL) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(power->device), TAG, "remove PCA9535");
        power->device = NULL;
    }
    ESP_RETURN_ON_ERROR(esp_board_periph_unref_handle(power->config->peripheral_name), TAG, "release bus");
    free(power);
    return ESP_OK;
}

static esp_err_t expander_read(void *handle, int pin, bool *high)
{
    const watcher_power_t *power = handle;
    if (pin < 0 || pin >= 16 || !high) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t reg = PCA9535_INPUT;
    uint8_t data[2];
    esp_err_t err = i2c_master_transmit_receive(power->device, &reg, 1, data, sizeof(data),
                                               power->config->timeout_ms);
    if (err == ESP_OK) {
        *high = (data[pin / 8] & (1U << (pin % 8))) != 0;
    }
    return err;
}

static esp_err_t expander_power_off(void *handle)
{
    const watcher_power_t *power = handle;
    // The supply can disappear before the transfer receives its final ACK.
    return hg_bmgr_i2c_update_le16(power->device, PCA9535_OUTPUT, 1U << power->config->latch_pin, 0);
}

CUSTOM_DEVICE_IMPLEMENT(expander_ctrl, power_init, power_deinit);
DEVICE_EXTRA_FUNC_REGISTER(expander_ctrl_read, expander_read);
DEVICE_EXTRA_FUNC_REGISTER(expander_ctrl_power_off, expander_power_off);
