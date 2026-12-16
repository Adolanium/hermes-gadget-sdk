// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
#include "driver/i2c_master.h"
#include "dev_audio_codec.h"
#include "esp_board_device.h"
#include "esp_board_manager.h"
#include "esp_board_periph.h"
#include "esp_log.h"
#include "es7243_adc.h"
#include "es7243e_adc.h"

static int watcher_adc_init(void *config, int size, void **handle)
{
    if (!config || size != sizeof(dev_audio_codec_config_t) || !handle) {
        return ESP_ERR_INVALID_ARG;
    }
    dev_audio_codec_config_t adc = *(const dev_audio_codec_config_t *)config;
    void *peripheral = NULL;
    esp_err_t err = esp_board_periph_ref_handle(adc.i2c_cfg.name, &peripheral);
    if (err != ESP_OK) {
        return err;
    }

    i2c_master_bus_handle_t bus = peripheral;
    if (i2c_master_probe(bus, adc.i2c_cfg.address >> 1, 50) != ESP_OK) {
        // The W1-A wiring uses 0x14. Also accept the standard ES7243E
        // address and the earlier ES7243 revision's 0x13 address.
        if (i2c_master_probe(bus, ES7243E_CODEC_DEFAULT_ADDR >> 1, 50) == ESP_OK) {
            adc.i2c_cfg.address = ES7243E_CODEC_DEFAULT_ADDR;
        } else if (i2c_master_probe(bus, ES7243_CODEC_DEFAULT_ADDR >> 1, 50) == ESP_OK) {
            adc.chip = "es7243";
            adc.i2c_cfg.address = ES7243_CODEC_DEFAULT_ADDR;
        }
    }
    err = dev_audio_codec_init(&adc, sizeof(adc), handle);
    const esp_err_t release = esp_board_periph_unref_handle(adc.i2c_cfg.name);
    if (release != ESP_OK) {
        ESP_LOGW("watcher_adc", "releasing ADC probe bus: %s", esp_err_to_name(release));
    }
    return err;
}

esp_err_t esp_board_runtime_pre_init(void)
{
    return esp_board_device_set_ops("audio_adc", watcher_adc_init, dev_audio_codec_deinit);
}

#if __has_include("esp_lcd_spd2010.h")
#include "esp_lcd_spd2010.h"

__attribute__((weak)) esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                                         const esp_lcd_panel_dev_config_t *config,
                                                         esp_lcd_panel_handle_t *panel)
{
    const spd2010_vendor_config_t vendor = {.flags.use_qspi_interface = true};
    esp_lcd_panel_dev_config_t panel_config = *config;
    panel_config.vendor_config = (void *)&vendor;
    return esp_lcd_new_panel_spd2010(io, &panel_config, panel);
}
#endif

#if __has_include("esp_lcd_touch_spd2010.h")
#include "esp_lcd_touch_spd2010.h"

__attribute__((weak)) esp_err_t lcd_touch_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                                         const esp_lcd_touch_config_t *config,
                                                         esp_lcd_touch_handle_t *touch)
{
    return esp_lcd_touch_new_i2c_spd2010(io, config, touch);
}
#endif
