// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "gen_board_device_custom.h"

typedef struct {
    const char *i2c_name;
    i2c_master_dev_handle_t device;
    bool power_key_ready;
} hg_bmgr_i2c_device_t;

static i2c_master_dev_handle_t hg_waveshare_i2c_device(void *handle)
{
    return ((const hg_bmgr_i2c_device_t *)handle)->device;
}

static esp_err_t hg_waveshare_i2c_open(const char *name, uint8_t address, uint32_t frequency,
                                      hg_bmgr_i2c_device_t **out)
{
    hg_bmgr_i2c_device_t *handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    void *bus = NULL;
    esp_err_t err = esp_board_periph_ref_handle(name, &bus);
    if (err != ESP_OK) {
        free(handle);
        return err;
    }
    err = i2c_master_probe(bus, address, 50);
    if (err == ESP_OK) {
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = address,
            .scl_speed_hz = frequency,
        };
        err = i2c_master_bus_add_device(bus, &config, &handle->device);
    }
    if (err != ESP_OK) {
        esp_board_periph_unref_handle(name);
        free(handle);
        return err;
    }
    handle->i2c_name = name;
    *out = handle;
    return ESP_OK;
}

static int hg_waveshare_i2c_close(void *handle)
{
    hg_bmgr_i2c_device_t *dev = handle;
    esp_err_t err = i2c_master_bus_rm_device(dev->device);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_board_periph_unref_handle(dev->i2c_name);
    free(dev);
    return err;
}

static esp_err_t hg_waveshare_i2c_read(i2c_master_dev_handle_t dev, uint8_t reg,
                                             void *data, size_t size)
{
    return i2c_master_transmit_receive(dev, &reg, 1, data, size, 50);
}

static esp_err_t hg_waveshare_i2c_write8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(dev, data, sizeof(data), 50);
}

static esp_err_t hg_waveshare_i2c_update(i2c_master_dev_handle_t dev,
                                               uint8_t reg, uint8_t clear, uint8_t set)
{
    uint8_t value = 0;
    esp_err_t err = hg_waveshare_i2c_read(dev, reg, &value, 1);
    return err == ESP_OK ? hg_waveshare_i2c_write8(dev, reg, (value & ~clear) | set) : err;
}

static esp_err_t hg_waveshare_axp2101_start(hg_bmgr_i2c_device_t *handle, bool power_key, int aldo1_mv)
{
    i2c_master_dev_handle_t dev = handle->device;
    /* Startup reads are the same as AxpPower::begin and hg::Axp2101::read. */
    uint8_t status[2], gauge_enable = 0, adc_enable = 0;
    esp_err_t err = hg_waveshare_i2c_read(dev, 0x00, status, sizeof(status));
    if (err == ESP_OK) {
        err = hg_waveshare_i2c_read(dev, 0x18, &gauge_enable, 1);
    }
    if (err == ESP_OK) {
        err = hg_waveshare_i2c_read(dev, 0x30, &adc_enable, 1);
    }
    if (err == ESP_OK && (status[0] & 0x08)) {
        uint8_t voltage[2], gauge;
        if (adc_enable & 0x01) {
            err = hg_waveshare_i2c_read(dev, 0x34, voltage, sizeof(voltage));
        }
        if (err == ESP_OK && (gauge_enable & 0x08)) {
            err = hg_waveshare_i2c_read(dev, 0xA4, &gauge, 1);
        }
    }
    if (err == ESP_OK && power_key) {
        esp_err_t key_err = hg_waveshare_i2c_update(dev, 0x41, 0, 0x08);
        if (key_err == ESP_OK) {
            key_err = hg_waveshare_i2c_write8(dev, 0x49, 0x08);
        }
        handle->power_key_ready = key_err == ESP_OK;
        if (!handle->power_key_ready) {
            ESP_LOGW("hg.bmgr.axp2101", "PWR key interrupt setup failed: %s", esp_err_to_name(key_err));
        }
    }
    if (err == ESP_OK && aldo1_mv) {
        /* Register 0x92 selects 500 mV + 100 mV times the five-bit value. */
        uint8_t voltage = 0, enabled = 0;
        const uint8_t voltage_code = (aldo1_mv - 500) / 100;
        err = hg_waveshare_i2c_read(dev, 0x92, &voltage, 1);
        if (err == ESP_OK) {
            err = hg_waveshare_i2c_read(dev, 0x90, &enabled, 1);
        }
        if (err == ESP_OK) {
            err = hg_waveshare_i2c_write8(dev, 0x92, (voltage & 0xe0) | voltage_code);
        }
        if (err == ESP_OK) {
            err = hg_waveshare_i2c_write8(dev, 0x90, enabled | 0x01);
        }
    }
    return err;
}

static int hg_waveshare_axp2101_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_pmic_axp2101_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_pmic_axp2101_config_t *config = cfg;
    hg_bmgr_i2c_device_t *handle = NULL;
    esp_err_t err = hg_waveshare_i2c_open(config->peripheral_name, config->addr,
                                         config->scl_speed_hz, &handle);
    if (err == ESP_OK) {
        err = hg_waveshare_axp2101_start(handle, config->has_pwr_key, (int)config->aldo1_mv);
        if (err != ESP_OK) {
            hg_waveshare_i2c_close(handle);
        }
    }
    if (err == ESP_OK) {
        *out = handle;
    }
    return err;
}

static bool hg_waveshare_axp2101_key_ready(void *handle)
{
    return ((const hg_bmgr_i2c_device_t *)handle)->power_key_ready;
}

CUSTOM_DEVICE_IMPLEMENT(pmic_axp2101, hg_waveshare_axp2101_init, hg_waveshare_i2c_close);
DEVICE_EXTRA_FUNC_REGISTER(pmic_axp2101_i2c, hg_waveshare_i2c_device);
DEVICE_EXTRA_FUNC_REGISTER(pmic_axp2101_key_ready, hg_waveshare_axp2101_key_ready);

static int hg_waveshare_rtc_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_rtc_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_rtc_config_t *config = cfg;
    hg_bmgr_i2c_device_t *handle = NULL;
    esp_err_t err = hg_waveshare_i2c_open(config->peripheral_name, config->addr,
                                         config->scl_speed_hz, &handle);
    if (err == ESP_OK) {
        *out = handle;
    }
    return err;
}

CUSTOM_DEVICE_IMPLEMENT(rtc, hg_waveshare_rtc_init, hg_waveshare_i2c_close);
DEVICE_EXTRA_FUNC_REGISTER(rtc_i2c, hg_waveshare_i2c_device);

static esp_err_t hg_waveshare_qmi8658_start(i2c_master_dev_handle_t dev)
{
    uint8_t whoami = 0;
    esp_err_t err = hg_waveshare_i2c_read(dev, 0x00, &whoami, 1);
    if (err != ESP_OK || whoami != 0x05) {
        return err == ESP_OK ? ESP_ERR_INVALID_RESPONSE : err;
    }
    err = hg_waveshare_i2c_write8(dev, 0x60, 0xB0);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(15) + 2);
    /* QMI8658 configuration from firmware/drivers/qmi8658.cpp. */
    const uint8_t boot_registers[][2] = {{0x02, 0x40}, {0x03, 0x1D}, {0x08, 0x01}};
    for (size_t i = 0; i < sizeof(boot_registers) / sizeof(boot_registers[0]); ++i) {
        const uint8_t reg = boot_registers[i][0];
        const uint8_t value = boot_registers[i][1];
        uint8_t readback = 0;
        err = hg_waveshare_i2c_write8(dev, reg, value);
        if (err == ESP_OK) {
            err = hg_waveshare_i2c_read(dev, reg, &readback, 1);
        }
        if (err != ESP_OK || value != readback) {
            return err == ESP_OK ? ESP_ERR_INVALID_RESPONSE : err;
        }
    }
    return ESP_OK;
}

static int hg_waveshare_imu_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_imu_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_imu_config_t *config = cfg;
    hg_bmgr_i2c_device_t *handle = NULL;
    esp_err_t err = hg_waveshare_i2c_open(config->peripheral_name, config->addr,
                                         config->scl_speed_hz, &handle);
    if (err == ESP_OK) {
        err = hg_waveshare_qmi8658_start(handle->device);
        if (err != ESP_OK) {
            hg_waveshare_i2c_close(handle);
        }
    }
    if (err == ESP_OK) {
        *out = handle;
    }
    return err;
}

CUSTOM_DEVICE_IMPLEMENT(imu, hg_waveshare_imu_init, hg_waveshare_i2c_close);
DEVICE_EXTRA_FUNC_REGISTER(imu_i2c, hg_waveshare_i2c_device);
