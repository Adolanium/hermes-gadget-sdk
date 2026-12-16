// SPDX-License-Identifier: MIT

#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"

#include "dev_button.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_manager.h"
#include "esp_board_periph.h"
#include "periph_gpio.h"

#include "gen_board_device_custom.h"

typedef struct {
    const dev_custom_expander_ctrl_config_t *config;
    i2c_master_dev_handle_t handle;
} pcf8574_t;

static int expander_init(void *config, int size, void **handle)
{
    if (size != sizeof(dev_custom_expander_ctrl_config_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const dev_custom_expander_ctrl_config_t *cfg = config;
    pcf8574_t *expander = calloc(1, sizeof(*expander));
    if (expander == NULL) {
        return ESP_ERR_NO_MEM;
    }

    void *bus = NULL;
    esp_err_t ret = esp_board_periph_ref_handle(cfg->peripheral_name, &bus);
    if (ret != ESP_OK) {
        free(expander);
        return ret;
    }

    const i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = cfg->addr,
        .scl_speed_hz = cfg->scl_speed_hz,
    };
    ret = i2c_master_bus_add_device(bus, &device, &expander->handle);
    if (ret != ESP_OK) {
        goto fail;
    }

    for (size_t i = 0; i < (size_t)cfg->sequence_count; ++i) {
        ret = i2c_master_transmit(expander->handle, &cfg->port_values[i], 1, cfg->timeout_ms);
        if (ret != ESP_OK) {
            i2c_master_bus_rm_device(expander->handle);
            goto fail;
        }
        if (cfg->delays_ms[i] > 0) {
            vTaskDelay(pdMS_TO_TICKS(cfg->delays_ms[i]) + 1);
        }
    }

    expander->config = cfg;
    *handle = expander;
    return ESP_OK;

fail:
    esp_board_periph_unref_handle(cfg->peripheral_name);
    free(expander);
    return ret;
}

static int expander_deinit(void *handle)
{
    pcf8574_t *expander = handle;
    esp_err_t ret = i2c_master_bus_rm_device(expander->handle);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_board_periph_unref_handle(expander->config->peripheral_name);
    free(expander);
    return ret;
}

CUSTOM_DEVICE_IMPLEMENT(expander_ctrl, expander_init, expander_deinit);

typedef struct {
    button_driver_t base;
    const pcf8574_t *expander;
    uint8_t pressed;
} pcf8574_button_t;

static uint8_t expander_button_level(button_driver_t *driver)
{
    pcf8574_button_t *button = (pcf8574_button_t *)driver;
    const pcf8574_t *expander = button->expander;
    uint8_t port = 0;
    if (i2c_master_receive(expander->handle, &port, 1, expander->config->timeout_ms) == ESP_OK) {
        const bool high = ((port >> expander->config->key_bit) & 1) != 0;
        button->pressed = high == expander->config->key_active_high;
    }
    return button->pressed;
}

static esp_err_t expander_button_delete(button_driver_t *driver)
{
    free(driver);
    return ESP_OK;
}

static button_driver_t *expander_button_create(const dev_button_config_t *config)
{
    (void)config;
    void *expander = NULL;
    if (esp_board_manager_get_device_handle("expander_ctrl", &expander) != ESP_OK) {
        return NULL;
    }
    pcf8574_button_t *button = calloc(1, sizeof(*button));
    if (button == NULL) {
        return NULL;
    }
    button->expander = expander;
    button->base.get_key_level = expander_button_level;
    button->base.del = expander_button_delete;
    return &button->base;
}

DEVICE_EXTRA_FUNC_REGISTER(btn_cancel, expander_button_create);

typedef struct {
    const dev_custom_rotary_encoder_config_t *config;
    gpio_num_t a;
    gpio_num_t b;
    uint8_t state;
    int8_t steps;
    int pending;
    portMUX_TYPE lock;
} quadrature_t;

static void encoder_edge(void *arg)
{
    static const int8_t step[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
    quadrature_t *encoder = arg;
    portENTER_CRITICAL_ISR(&encoder->lock);
    const uint8_t next = (gpio_get_level(encoder->a) << 1) | gpio_get_level(encoder->b);
    encoder->steps += step[(encoder->state << 2) | next];
    encoder->state = next;
    const int8_t detent = encoder->config->steps_per_detent;
    if (encoder->steps >= detent || encoder->steps <= -detent) {
        encoder->pending += encoder->steps > 0 ? 1 : -1;
        encoder->steps = 0;
    }
    portEXIT_CRITICAL_ISR(&encoder->lock);
}

static int take_encoder_detents(void *handle)
{
    quadrature_t *encoder = handle;
    portENTER_CRITICAL(&encoder->lock);
    const int detents = encoder->pending;
    encoder->pending = 0;
    portEXIT_CRITICAL(&encoder->lock);
    return detents;
}

DEVICE_EXTRA_FUNC_REGISTER(rotary_encoder_take, take_encoder_detents);

static int encoder_init(void *config, int size, void **handle)
{
    if (size != sizeof(dev_custom_rotary_encoder_config_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const dev_custom_rotary_encoder_config_t *cfg = config;
    quadrature_t *encoder = calloc(1, sizeof(*encoder));
    if (encoder == NULL) {
        return ESP_ERR_NO_MEM;
    }
    encoder->config = cfg;
    encoder->lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;

    void *gpio = NULL;
    esp_err_t ret = esp_board_periph_ref_handle(cfg->peripheral_names[0], &gpio);
    if (ret != ESP_OK) {
        free(encoder);
        return ret;
    }
    encoder->a = ((const periph_gpio_handle_t *)gpio)->gpio_num;
    ret = esp_board_periph_ref_handle(cfg->peripheral_names[1], &gpio);
    if (ret != ESP_OK) {
        goto release_a;
    }
    encoder->b = ((const periph_gpio_handle_t *)gpio)->gpio_num;
    encoder->state = (gpio_get_level(encoder->a) << 1) | gpio_get_level(encoder->b);

    ret = gpio_install_isr_service(0);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        goto release_b;
    }
    ret = gpio_set_intr_type(encoder->a, GPIO_INTR_ANYEDGE);
    if (ret == ESP_OK) {
        ret = gpio_set_intr_type(encoder->b, GPIO_INTR_ANYEDGE);
    }
    if (ret != ESP_OK) {
        goto release_b;
    }
    ret = gpio_isr_handler_add(encoder->a, encoder_edge, encoder);
    if (ret != ESP_OK) {
        goto release_b;
    }
    ret = gpio_isr_handler_add(encoder->b, encoder_edge, encoder);
    if (ret != ESP_OK) {
        gpio_isr_handler_remove(encoder->a);
        goto release_b;
    }

    *handle = encoder;
    return ESP_OK;

release_b:
    esp_board_periph_unref_handle(cfg->peripheral_names[1]);
release_a:
    esp_board_periph_unref_handle(cfg->peripheral_names[0]);
    free(encoder);
    return ret;
}

static int encoder_deinit(void *handle)
{
    quadrature_t *encoder = handle;
    gpio_isr_handler_remove(encoder->a);
    gpio_isr_handler_remove(encoder->b);
    const dev_custom_rotary_encoder_config_t *cfg = encoder->config;
    esp_err_t b_ret = esp_board_periph_unref_handle(cfg->peripheral_names[1]);
    esp_err_t a_ret = esp_board_periph_unref_handle(cfg->peripheral_names[0]);
    free(encoder);
    return b_ret != ESP_OK ? b_ret : a_ret;
}

CUSTOM_DEVICE_IMPLEMENT(rotary_encoder, encoder_init, encoder_deinit);
