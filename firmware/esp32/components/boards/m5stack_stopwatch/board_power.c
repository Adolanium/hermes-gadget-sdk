// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
// Power and reset ordering from Hermes firmware/drivers/stopwatch.cpp and
// port_stopwatch.cpp. M5PM1 and M5IOE1 register sources are listed in NOTICE.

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
    PM1_I2C_CONFIG = 0x09,
    PM1_WATCHDOG = 0x0a,
    PM1_IRQ_MASK_1 = 0x43,
    PM1_IRQ_MASK_2 = 0x44,
    PM1_IRQ_MASK_3 = 0x45,
    PM1_KEY_CONFIG = 0x49,
    PM1_NO_CLICK_RESET = 0x01,
    PM1_HOLD_DURATION_MASK = 0x18,
    PM1_HOLD_FOUR_SECONDS = 0x18,
    IOE_MODE = 0x03,
    IOE_OUT = 0x05,
    IOE_OPEN_DRAIN = 0x13,
    IOE_PWM1 = 0x1b,
    IOE_I2C_CONFIG = 0x23,
};

static const char *TAG = "hg.stopwatch";

typedef struct {
    const dev_custom_m5_stopwatch_config_t *config;
    i2c_master_dev_handle_t pm1;
    i2c_master_dev_handle_t ioe1;
} stopwatch_power_t;

static esp_err_t start_pm1(i2c_master_dev_handle_t pm1)
{
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_write_u8(pm1, PM1_I2C_CONFIG, 0), TAG, "PM1 idle");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_write_u8(pm1, PM1_WATCHDOG, 0), TAG, "PM1 watchdog");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(pm1, PM1_KEY_CONFIG,
                                            PM1_NO_CLICK_RESET | PM1_HOLD_DURATION_MASK,
                                            PM1_NO_CLICK_RESET | PM1_HOLD_FOUR_SECONDS),
                        TAG, "PM1 key mode");
    // The red key is polled. Disable the PM1's interrupt line.
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_write_u8(pm1, PM1_IRQ_MASK_1, 0x1f), TAG, "PM1 IRQ mask 1");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_write_u8(pm1, PM1_IRQ_MASK_2, 0x3f), TAG, "PM1 IRQ mask 2");
    return hg_bmgr_i2c_write_u8(pm1, PM1_IRQ_MASK_3, 0x07);
}

static esp_err_t start_ioe1(const stopwatch_power_t *power)
{
    const dev_custom_m5_stopwatch_config_t *config = power->config;
    const i2c_master_dev_handle_t ioe1 = power->ioe1;
    const uint16_t supplies = (1U << config->audio_enable_bit) | (1U << config->lcd_enable_bit);
    const uint16_t resets = (1U << config->touch_reset_bit) | (1U << config->lcd_reset_bit);
    const uint16_t outputs = supplies | resets | (1U << config->motor_bit) | (1U << config->amp_enable_bit);

    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(ioe1, IOE_I2C_CONFIG, 0x000f, 0), TAG, "IOE1 idle");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_write_le16(ioe1, IOE_PWM1, 0), TAG, "IOE1 motor");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(ioe1, IOE_OPEN_DRAIN, outputs, 0), TAG, "IOE1 drive");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(ioe1, IOE_OUT, outputs, supplies | resets), TAG, "IOE1 startup levels");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(ioe1, IOE_MODE, outputs, outputs), TAG, "IOE1 outputs");
    vTaskDelay(pdMS_TO_TICKS(config->supply_settle_ms));
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(ioe1, IOE_OUT, resets, 0), TAG, "IOE1 assert resets");
    vTaskDelay(pdMS_TO_TICKS(config->reset_pulse_ms));
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_le16(ioe1, IOE_OUT, resets, resets), TAG, "IOE1 release resets");
    vTaskDelay(pdMS_TO_TICKS(config->reset_settle_ms));
    return ESP_OK;
}

static int power_init(void *cfg, int cfg_size, void **handle)
{
    if (cfg == NULL || cfg_size != sizeof(dev_custom_m5_stopwatch_config_t) || handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const dev_custom_m5_stopwatch_config_t *config = cfg;
    const int bits[] = {config->audio_enable_bit, config->lcd_enable_bit, config->touch_reset_bit,
                        config->lcd_reset_bit, config->motor_bit, config->amp_enable_bit};
    uint16_t used = 0;
    for (size_t i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i) {
        if (bits[i] < 0 || bits[i] >= 14 || (used & (1U << bits[i]))) {
            return ESP_ERR_INVALID_ARG;
        }
        used |= 1U << bits[i];
    }

    stopwatch_power_t *power = calloc(1, sizeof(*power));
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
    err = hg_bmgr_i2c_add(bus, config->pm1_addr, config->pm1_hz, &power->pm1);
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_add(bus, config->ioe1_addr, config->ioe1_hz, &power->ioe1);
    }
    if (err == ESP_OK) {
        err = start_pm1(power->pm1);
    }
    if (err == ESP_OK) {
        err = start_ioe1(power);
    }
    if (err != ESP_OK) {
        if (power->ioe1 != NULL) {
            i2c_master_bus_rm_device(power->ioe1);
        }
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
    stopwatch_power_t *power = handle;
    if (power->ioe1 != NULL) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(power->ioe1), TAG, "remove IOE1");
        power->ioe1 = NULL;
    }
    if (power->pm1 != NULL) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(power->pm1), TAG, "remove PM1");
        power->pm1 = NULL;
    }
    ESP_RETURN_ON_ERROR(esp_board_periph_unref_handle(power->config->peripheral_name), TAG, "release bus");
    free(power);
    return ESP_OK;
}

static i2c_master_dev_handle_t pm1_handle(void *handle)
{
    return ((const stopwatch_power_t *)handle)->pm1;
}

static i2c_master_dev_handle_t ioe1_handle(void *handle)
{
    return ((const stopwatch_power_t *)handle)->ioe1;
}

CUSTOM_DEVICE_IMPLEMENT(m5_stopwatch, power_init, power_deinit);
DEVICE_EXTRA_FUNC_REGISTER(m5_stopwatch_pm1, pm1_handle);
DEVICE_EXTRA_FUNC_REGISTER(m5_stopwatch_ioe1, ioe1_handle);
