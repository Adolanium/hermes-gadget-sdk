// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
// M5PM1 startup from Hermes firmware/drivers/sticks3.cpp and port_sticks3.cpp.
// The register and wiring references are in NOTICE.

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

static esp_err_t hg_bmgr_i2c_write_u8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(dev, data, sizeof(data), HG_BMGR_I2C_TIMEOUT_MS);
}

static esp_err_t hg_bmgr_i2c_update_u8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t mask,
                                            uint8_t value)
{
    uint8_t old;
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, &old, 1, HG_BMGR_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    const uint8_t next = (old & ~mask) | (value & mask);
    return next == old ? ESP_OK : hg_bmgr_i2c_write_u8(dev, reg, next);
}

enum {
    PM1_I2C_CONFIG = 0x09,
    PM1_WATCHDOG = 0x0a,
    PM1_GPIO_MODE = 0x10,
    PM1_GPIO_OUT = 0x11,
    PM1_GPIO_DRIVE = 0x13,
    PM1_GPIO_FUNCTION = 0x16,
};

typedef struct {
    const dev_custom_m5_sticks3_config_t *config;
    i2c_master_dev_handle_t pm1;
} sticks3_power_t;

static const char *TAG = "bmgr_sticks3";

static esp_err_t start_pm1(const sticks3_power_t *power)
{
    const dev_custom_m5_sticks3_config_t *config = power->config;
    const i2c_master_dev_handle_t pm1 = power->pm1;
    const uint8_t lcd = 1 << config->lcd_enable_bit;
    const uint8_t amplifier = 1 << config->amp_enable_bit;
    const uint8_t charge = 1 << config->charge_status_bit;
    const uint8_t outputs = lcd | amplifier;
    const uint8_t function_mask = (3 << (2 * config->lcd_enable_bit)) |
                                  (3 << (2 * config->amp_enable_bit)) |
                                  (3 << (2 * config->charge_status_bit));

    // Disable idle sleep and the watchdog left by a previous image. Set output
    // latches before directions so the LCD powers on with the amplifier off.
    esp_err_t err = hg_bmgr_i2c_write_u8(pm1, PM1_I2C_CONFIG, 0);
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_write_u8(pm1, PM1_WATCHDOG, 0);
    }
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_update_u8(pm1, PM1_GPIO_FUNCTION, function_mask, 0);
    }
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_update_u8(pm1, PM1_GPIO_DRIVE, outputs, 0);
    }
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_update_u8(pm1, PM1_GPIO_OUT, outputs, lcd);
    }
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_update_u8(pm1, PM1_GPIO_MODE, outputs | charge, outputs);
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(config->lcd_settle_ms));
    }
    return err;
}

static int power_init(void *cfg, int cfg_size, void **handle)
{
    if (cfg == NULL || cfg_size != sizeof(dev_custom_m5_sticks3_config_t) || handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const dev_custom_m5_sticks3_config_t *config = cfg;
    int lcd_bit = config->lcd_enable_bit;
    int amp_bit = config->amp_enable_bit;
    int charge_bit = config->charge_status_bit;
    if (lcd_bit < 0 || lcd_bit > 3 || amp_bit < 0 || amp_bit > 3 ||
        charge_bit < 0 || charge_bit > 3 || lcd_bit == amp_bit ||
        lcd_bit == charge_bit || amp_bit == charge_bit) {
        return ESP_ERR_INVALID_ARG;
    }

    sticks3_power_t *power = calloc(1, sizeof(*power));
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
    err = i2c_master_probe(bus, config->pm1_addr, HG_BMGR_I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_add(bus, config->pm1_addr, config->pm1_hz, &power->pm1);
    }
    if (err == ESP_OK) {
        err = start_pm1(power);
    }
    if (err != ESP_OK) {
        if (power->pm1 != NULL) {
            i2c_master_bus_rm_device(power->pm1);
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
    sticks3_power_t *power = handle;
    const dev_custom_m5_sticks3_config_t *config = power->config;
    if (power->pm1 != NULL) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(power->pm1), TAG, "remove PM1");
        power->pm1 = NULL;
    }
    ESP_RETURN_ON_ERROR(esp_board_periph_unref_handle(config->peripheral_name), TAG, "release I2C bus");
    free(power);
    return ESP_OK;
}

static i2c_master_dev_handle_t pm1_handle(void *handle)
{
    return ((const sticks3_power_t *)handle)->pm1;
}

CUSTOM_DEVICE_IMPLEMENT(m5_sticks3, power_init, power_deinit);
DEVICE_EXTRA_FUNC_REGISTER(m5_sticks3_pm1, pm1_handle);
