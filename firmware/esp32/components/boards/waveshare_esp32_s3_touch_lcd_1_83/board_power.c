// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdlib.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "dev_power_ctrl.h"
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

static int axp_audio_init(const dev_power_ctrl_config_t *cfg, void **context)
{
    (void)cfg;
    esp_err_t err = esp_board_device_init("pmic_axp2101");
    if (err != ESP_OK) {
        return err;
    }
    err = esp_board_device_get_handle("pmic_axp2101", context);
    if (err != ESP_OK) {
        esp_board_device_deinit("pmic_axp2101");
    }
    return err;
}

static int axp_audio_deinit(void *context)
{
    (void)context;
    return esp_board_device_deinit("pmic_axp2101");
}

static int axp_audio_set_power(void *context, const char *consumer, bool on)
{
    (void)context;
    (void)consumer;
    (void)on;
    // The PMIC factory enables ALDO1 at startup. It remains on between streams.
    return ESP_OK;
}

static const dev_power_ctrl_custom_ops_t s_axp_audio_ops = {
    .init = axp_audio_init,
    .deinit = axp_audio_deinit,
    .set_power = axp_audio_set_power,
};

DEVICE_EXTRA_FUNC_REGISTER(power_audio_axp, &s_axp_audio_ops);
