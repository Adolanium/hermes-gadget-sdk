// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_io_expander.h"
#include "gen_board_device_custom.h"

/* The stock gpio_expander device owns the I2C bus reference. The TCA9554
 * constructor used here leaves the hardware latches untouched. The registry
 * driver's constructor resets all eight lines, including unrelated outputs.
 */
typedef struct {
    esp_io_expander_t base;
    i2c_master_dev_handle_t device;
} hg_waveshare_tca9554_t;

static esp_err_t hg_waveshare_tca_read(esp_io_expander_t *base, uint8_t reg, uint32_t *value)
{
    const hg_waveshare_tca9554_t *handle = (hg_waveshare_tca9554_t *)base;
    uint8_t raw = 0;
    esp_err_t err = i2c_master_transmit_receive(handle->device, &reg, 1, &raw, 1, 50);
    if (err == ESP_OK) {
        *value = raw;
    }
    return err;
}

static esp_err_t hg_waveshare_tca_write(esp_io_expander_t *base, uint8_t reg, uint32_t value)
{
    const hg_waveshare_tca9554_t *handle = (hg_waveshare_tca9554_t *)base;
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(handle->device, data, sizeof(data), 50);
}

static esp_err_t hg_waveshare_tca_read_input(esp_io_expander_t *base, uint32_t *value)
{
    return hg_waveshare_tca_read(base, 0x00, value);
}

static esp_err_t hg_waveshare_tca_read_output(esp_io_expander_t *base, uint32_t *value)
{
    return hg_waveshare_tca_read(base, 0x01, value);
}

static esp_err_t hg_waveshare_tca_write_output(esp_io_expander_t *base, uint32_t value)
{
    return hg_waveshare_tca_write(base, 0x01, value);
}

static esp_err_t hg_waveshare_tca_read_direction(esp_io_expander_t *base, uint32_t *value)
{
    return hg_waveshare_tca_read(base, 0x03, value);
}

static esp_err_t hg_waveshare_tca_write_direction(esp_io_expander_t *base, uint32_t value)
{
    return hg_waveshare_tca_write(base, 0x03, value);
}

static esp_err_t hg_waveshare_tca_del(esp_io_expander_t *base)
{
    hg_waveshare_tca9554_t *handle = (hg_waveshare_tca9554_t *)base;
    esp_err_t err = i2c_master_bus_rm_device(handle->device);
    if (err == ESP_OK) {
        free(handle);
    }
    return err;
}

esp_err_t io_expander_factory_entry_t(i2c_master_bus_handle_t bus, uint16_t address,
                                     esp_io_expander_handle_t *out)
{
    if (!bus || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    hg_waveshare_tca9554_t *handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    const i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &device, &handle->device);
    if (err != ESP_OK) {
        free(handle);
        return err;
    }
    handle->base.config.io_count = 8;
    handle->base.config.flags.dir_out_bit_zero = true;
    handle->base.read_input_reg = hg_waveshare_tca_read_input;
    handle->base.read_output_reg = hg_waveshare_tca_read_output;
    handle->base.write_output_reg = hg_waveshare_tca_write_output;
    handle->base.read_direction_reg = hg_waveshare_tca_read_direction;
    handle->base.write_direction_reg = hg_waveshare_tca_write_direction;
    handle->base.del = hg_waveshare_tca_del;
    *out = &handle->base;
    return ESP_OK;
}

static int hg_waveshare_expander_ctrl_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_expander_ctrl_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_expander_ctrl_config_t *config = cfg;
    void *handle = NULL;
    esp_err_t err = esp_board_device_get_handle("gpio_expander", &handle);
    if (err != ESP_OK) {
        return err;
    }
    esp_io_expander_handle_t expander = *(esp_io_expander_handle_t *)handle;
    const uint32_t mask = config->reset_pins_mask;
    if (!mask) {
        *out = expander;
        return ESP_OK;
    }

    uint32_t output = 0, direction = 0;
    err = hg_waveshare_tca_read_output(expander, &output);
    if (err == ESP_OK) {
        err = hg_waveshare_tca_read_direction(expander, &direction);
    }
    if (err != ESP_OK) {
        return err;
    }
    /* Same order as firmware/drivers/tca9554.hpp: latch low, then switch the
     * pin direction, then release all reset and rail bits together.
     */
    err = hg_waveshare_tca_write_output(expander, output & ~mask);
    if (err == ESP_OK) {
        err = hg_waveshare_tca_write_direction(expander, direction & ~mask);
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(config->hold_ms) + 1);
        err = hg_waveshare_tca_write_output(expander, output | mask);
    }
    if (err != ESP_OK) {
        hg_waveshare_tca_write_output(expander, output);
        hg_waveshare_tca_write_direction(expander, direction);
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS((uint32_t)config->settle_ms) + 1);
    *out = expander;
    return ESP_OK;
}

CUSTOM_DEVICE_IMPLEMENT(expander_ctrl, hg_waveshare_expander_ctrl_init, NULL);
