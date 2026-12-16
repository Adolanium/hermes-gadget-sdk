// SPDX-License-Identifier: MIT

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/dac_cosine.h"
#include "esp_lcd_panel_st7789.h"

#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "periph_dac.h"

#include "gen_board_device_custom.h"

__attribute__((weak)) esp_err_t lcd_panel_factory_entry_t(
    esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config, esp_lcd_panel_handle_t *panel)
{
    return esp_lcd_new_panel_st7789(io, config, panel);
}

static int dac_speaker_init(void *config, int size, void **handle)
{
    if (size != sizeof(dev_custom_dac_speaker_config_t)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const dev_custom_dac_speaker_config_t *cfg = config;
    void *dac = NULL;
    esp_err_t ret = esp_board_periph_ref_handle(cfg->peripheral_name, &dac);
    if (ret != ESP_OK) {
        return ret;
    }
    const periph_dac_handle_t *driver = dac;

    for (int i = 0; i < cfg->beep_count; ++i) {
        ret = dac_cosine_start(driver->cosine);
        if (ret != ESP_OK) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(cfg->beep_ms));
        ret = dac_cosine_stop(driver->cosine);
        if (ret != ESP_OK || i + 1 == cfg->beep_count) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(cfg->gap_ms));
    }

    esp_err_t release_ret = esp_board_periph_unref_handle(cfg->peripheral_name);
    if (ret == ESP_OK && release_ret == ESP_OK) {
        *handle = config;
    }
    return ret != ESP_OK ? ret : release_ret;
}

static int dac_speaker_deinit(void *handle)
{
    // Initialization emits the chime and releases the DAC before returning.
    return ESP_OK;
}

CUSTOM_DEVICE_IMPLEMENT(dac_speaker, dac_speaker_init, dac_speaker_deinit);
