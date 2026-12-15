// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
// CoreS3 startup from Hermes firmware/drivers/cores3.cpp and port_cores3.cpp.
// The AXP2101 and AW9523 sources are listed in the Hermes hardware guide.

#include <stdint.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "dev_display_lcd.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "gen_board_device_custom.h"
#include "periph_spi.h"
#include "panel_probe.h"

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
    AXP2101_LDO_ENABLE = 0x90,
    AXP2101_ALDO1_VOLTAGE = 0x92,
    AXP2101_ALDO2_VOLTAGE = 0x93,
    AXP2101_VOLTAGE_MASK = 0x1f,
    AXP2101_AUDIO_ALDOS = 0x03,
    AXP2101_BACKLIGHT_DLDO1 = 0x80,

    AW9523_OUTPUT_0 = 0x02,
    AW9523_OUTPUT_1 = 0x03,
    AW9523_DIRECTION_0 = 0x04,
    AW9523_DIRECTION_1 = 0x05,
    AW9523_GLOBAL_CONTROL = 0x11,
    AW9523_GPIO_MODE_0 = 0x12,
    AW9523_GPIO_MODE_1 = 0x13,
    AW9523_PORT0_PUSH_PULL = 0x10,
};

static const char *TAG = "hg.cores3";

typedef struct {
    const dev_custom_m5_cores3_config_t *config;
    i2c_master_dev_handle_t axp;
    i2c_master_dev_handle_t expander;
    cores3_lcd_variant_t variant;
} cores3_power_t;

static esp_err_t start_power(const cores3_power_t *power)
{
    const dev_custom_m5_cores3_config_t *cfg = power->config;
    const i2c_master_dev_handle_t axp = power->axp;
    const i2c_master_dev_handle_t aw = power->expander;
    const uint8_t reset0 = (1U << cfg->touch_reset_bit) | (1U << cfg->amp_reset_bit);
    const uint8_t reset1 = 1U << (cfg->lcd_reset_bit - 8);
    const uint8_t boost = 1U << (cfg->boost_enable_bit - 8);
    const uint8_t outputs1 = reset1 | boost;

    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(axp, AXP2101_ALDO1_VOLTAGE, AXP2101_VOLTAGE_MASK,
                                            (cfg->audio_logic_mv - 500) / 100),
                        TAG, "amplifier logic supply");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(axp, AXP2101_ALDO2_VOLTAGE, AXP2101_VOLTAGE_MASK,
                                            (cfg->audio_mic_mv - 500) / 100),
                        TAG, "microphone supply");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(axp, AXP2101_LDO_ENABLE, AXP2101_AUDIO_ALDOS, AXP2101_AUDIO_ALDOS),
                        TAG, "audio supplies");

    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_OUTPUT_0, reset0, 0), TAG, "hold touch and amplifier reset");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_OUTPUT_1, outputs1, boost), TAG, "hold LCD reset");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_GPIO_MODE_0, reset0, reset0), TAG, "port 0 GPIO mode");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_GPIO_MODE_1, outputs1, outputs1), TAG, "port 1 GPIO mode");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_GLOBAL_CONTROL, AW9523_PORT0_PUSH_PULL,
                                            AW9523_PORT0_PUSH_PULL), TAG, "port 0 push-pull");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_DIRECTION_0, reset0, 0), TAG, "port 0 output");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_DIRECTION_1, outputs1, 0), TAG, "port 1 output");
    vTaskDelay(pdMS_TO_TICKS(cfg->reset_pulse_ms));
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_OUTPUT_0, reset0, reset0), TAG, "release touch and amplifier");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_OUTPUT_1, reset1, reset1), TAG, "release LCD");
    vTaskDelay(pdMS_TO_TICKS(cfg->reset_settle_ms));
    return hg_bmgr_i2c_update_u8(axp, AXP2101_LDO_ENABLE, AXP2101_BACKLIGHT_DLDO1, 0);
}

static cores3_lcd_variant_t detect_panel(i2c_master_bus_handle_t bus, const dev_custom_m5_cores3_config_t *cfg)
{
    cores3_lcd_variant_t variant = CORES3_LCD_UNKNOWN;
    i2c_master_dev_handle_t touch = NULL;
    uint8_t version = 0;
    if (hg_bmgr_i2c_add(bus, cfg->touch_addr, cfg->touch_probe_hz, &touch) == ESP_OK) {
        const uint8_t reg = 0xa6;
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (hg_bmgr_i2c_write_u8(touch, 0x00, 0x00) == ESP_OK &&
                i2c_master_transmit_receive(touch, &reg, 1, &version, 1, HG_BMGR_I2C_TIMEOUT_MS) == ESP_OK) {
                if (version == 0x10) {
                    variant = CORES3_LCD_ILI9342C;
                    break;
                }
                if (version == 0x12) {
                    variant = CORES3_LCD_ILI9342E;
                    break;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        i2c_master_bus_rm_device(touch);
    }
    if (variant != CORES3_LCD_UNKNOWN) {
        return variant;
    }

    const dev_display_lcd_config_t *lcd = NULL;
    const periph_spi_config_t *spi = NULL;
    if (esp_board_device_get_config("display_lcd", (void **)&lcd) != ESP_OK ||
        esp_board_periph_get_config(lcd->sub_cfg.spi.spi_name, (void **)&spi) != ESP_OK) {
        return CORES3_LCD_UNKNOWN;
    }
    const esp_lcd_panel_io_spi_config_t *io = &lcd->sub_cfg.spi.io_spi_config;
    ESP_LOGI(TAG, "Unknown touch firmware 0x%02x, probing LCD registers", version);
    return cores3_detect_lcd_registers(io->cs_gpio_num, io->dc_gpio_num,
                                      spi->spi_bus_config.sclk_io_num, spi->spi_bus_config.mosi_io_num);
}

static int power_init(void *cfg, int cfg_size, void **handle)
{
    if (cfg == NULL || cfg_size != sizeof(dev_custom_m5_cores3_config_t) || handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const dev_custom_m5_cores3_config_t *config = cfg;
    if (config->touch_reset_bit < 0 || config->touch_reset_bit >= 8 ||
        config->amp_reset_bit < 0 || config->amp_reset_bit >= 8 ||
        config->lcd_reset_bit < 8 || config->lcd_reset_bit >= 16 ||
        config->boost_enable_bit < 8 || config->boost_enable_bit >= 16 ||
        config->audio_logic_mv < 500 || config->audio_logic_mv > 3500 ||
        config->audio_mic_mv < 500 || config->audio_mic_mv > 3500) {
        return ESP_ERR_INVALID_ARG;
    }

    cores3_power_t *power = calloc(1, sizeof(*power));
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
    err = hg_bmgr_i2c_add(bus, config->axp_addr, config->scl_speed_hz, &power->axp);
    if (err == ESP_OK) {
        err = hg_bmgr_i2c_add(bus, config->aw9523_addr, config->scl_speed_hz, &power->expander);
    }
    if (err == ESP_OK) {
        err = start_power(power);
    }
    if (err != ESP_OK) {
        if (power->expander != NULL) {
            i2c_master_bus_rm_device(power->expander);
        }
        if (power->axp != NULL) {
            i2c_master_bus_rm_device(power->axp);
        }
        esp_board_periph_unref_handle(config->peripheral_name);
        free(power);
        return err;
    }
    power->variant = detect_panel(bus, config);
    *handle = power;
    return ESP_OK;
}

static int power_deinit(void *handle)
{
    cores3_power_t *power = handle;
    if (power->expander != NULL) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(power->expander), TAG, "remove AW9523");
        power->expander = NULL;
    }
    if (power->axp != NULL) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(power->axp), TAG, "remove AXP2101");
        power->axp = NULL;
    }
    ESP_RETURN_ON_ERROR(esp_board_periph_unref_handle(power->config->peripheral_name), TAG, "release bus");
    free(power);
    return ESP_OK;
}

cores3_lcd_variant_t cores3_board_lcd_variant(void)
{
    cores3_power_t *power = NULL;
    if (esp_board_device_get_handle("m5_cores3", (void **)&power) != ESP_OK || power == NULL) {
        return CORES3_LCD_UNKNOWN;
    }
    return power->variant;
}

static i2c_master_dev_handle_t axp_handle(void *handle)
{
    return ((const cores3_power_t *)handle)->axp;
}

static i2c_master_dev_handle_t expander_handle(void *handle)
{
    return ((const cores3_power_t *)handle)->expander;
}

static esp_err_t sd_power(void *handle, bool on)
{
    const cores3_power_t *power = handle;
    const int pin = power->config->sd_enable_bit;
    if (pin < 0 || pin >= 8) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t mask = 1U << pin;
    const i2c_master_dev_handle_t aw = power->expander;
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_OUTPUT_0, mask, on ? mask : 0),
                        TAG, "SD supply latch");
    ESP_RETURN_ON_ERROR(hg_bmgr_i2c_update_u8(aw, AW9523_GPIO_MODE_0, mask, mask),
                        TAG, "SD GPIO mode");
    return hg_bmgr_i2c_update_u8(aw, AW9523_DIRECTION_0, mask, 0);
}

CUSTOM_DEVICE_IMPLEMENT(m5_cores3, power_init, power_deinit);
DEVICE_EXTRA_FUNC_REGISTER(m5_cores3_axp, axp_handle);
DEVICE_EXTRA_FUNC_REGISTER(m5_cores3_expander, expander_handle);
DEVICE_EXTRA_FUNC_REGISTER(m5_cores3_sd_power, sd_power);
