// SPDX-License-Identifier: MIT

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_board_device.h"
#include "esp_io_expander.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_tt21100.h"

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *cfg,
                                    esp_lcd_panel_handle_t *out)
{
    esp_io_expander_handle_t *expander = NULL;
    esp_err_t err = esp_board_device_get_handle("gpio_expander", (void **)&expander);
    if (err != ESP_OK) {
        return err;
    }
    /* P3 keeps LCD/touch enabled. Only P2 changes during this reset. */
    err = esp_io_expander_set_level(*expander, IO_EXPANDER_PIN_NUM_2, 0);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(10) + 1);
        err = esp_io_expander_set_level(*expander, IO_EXPANDER_PIN_NUM_2, 1);
    }
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(20) + 1);
    return esp_lcd_new_panel_ili9341(io, cfg, out);
}

/* BMGR publishes the selected eight-bit address before calling the factory. */
esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_touch_config_t *cfg,
                                    esp_lcd_touch_handle_t *out)
{
    uint16_t address;
    esp_err_t err = esp_board_device_get_i2c_effective_addr("lcd_touch", &address);
    if (err != ESP_OK) {
        return err;
    }
    esp_lcd_touch_config_t touch = *cfg;
    if (address == 0x48) {
        touch.flags.mirror_x = true;
        return esp_lcd_touch_new_i2c_tt21100(io, &touch, out);
    }
    if (address == 0xBA || address == 0x28) {
        return esp_lcd_touch_new_i2c_gt911(io, &touch, out);
    }
    return ESP_ERR_NOT_SUPPORTED;
}
