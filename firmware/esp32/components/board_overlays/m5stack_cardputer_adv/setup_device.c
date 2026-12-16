// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "dev_audio_codec.h"
#include "esp_board_device.h"
#include "esp_board_manager.h"

esp_err_t esp_board_runtime_pre_init(void)
{
    void *config = NULL;
    esp_err_t err = esp_board_device_get_config("audio_dac", &config);
    if (err != ESP_OK) {
        return err;
    }

    // BMGR 0.7.6 generates pa_gain but has no YAML field for the PA supply.
    dev_audio_codec_config_t dac = *(const dev_audio_codec_config_t *)config;
    dac.codec_pa_cfg.hw_gain.pa_voltage = 3.3f;
    return esp_board_device_override_config("audio_dac", &dac, sizeof(dac));
}

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                                         const esp_lcd_panel_dev_config_t *config,
                                                         esp_lcd_panel_handle_t *panel)
{
    esp_err_t err = esp_lcd_new_panel_st7789(io, config, panel);
    if (err != ESP_OK) {
        return err;
    }
    // The landscape window starts at column 40, row 53 in controller RAM.
    return esp_lcd_panel_set_gap(*panel, 40, 53);
}
