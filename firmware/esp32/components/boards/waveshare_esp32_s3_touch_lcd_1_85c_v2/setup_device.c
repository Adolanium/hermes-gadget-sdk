/* SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors */
/* SPDX-License-Identifier: MIT */

#include <stdlib.h>
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "dev_display_lcd.h"
#include "esp_board_device.h"
#include "esp_board_entry.h"
#include "esp_board_periph.h"
#include "gen_board_device_custom.h"
#include "periph_spi.h"

esp_err_t hg_bmgr_new_ws185_st77916(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *config,
                                   bool newer, esp_lcd_panel_handle_t *out);

/* The legacy port reads 0x04 at 3 MHz. Stock BMGR creates the 80 MHz display IO
 * before calling its factory, so probe in a prerequisite with a temporary IO.
 */
static int panel_id_init(void *cfg, int cfg_size, void **out)
{
    if (!cfg || cfg_size != sizeof(dev_custom_panel_id_config_t) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    const dev_custom_panel_id_config_t *probe = cfg;
    void *display = NULL;
    esp_err_t err = esp_board_device_get_config("display_lcd", &display);
    if (err != ESP_OK) {
        return err;
    }
    const dev_display_lcd_config_t *panel = display;
    esp_lcd_panel_io_spi_config_t io_config = panel->sub_cfg.spi.io_spi_config;
    io_config.pclk_hz = probe->probe_hz;

    void *spi = NULL;
    err = esp_board_periph_ref_handle(probe->peripheral_name, &spi);
    if (err != ESP_OK) {
        return err;
    }
    const periph_spi_handle_t *bus = spi;
    esp_lcd_panel_io_handle_t io = NULL;
    uint8_t id[4] = {0};
    err = esp_lcd_new_panel_io_spi(bus->spi_port, &io_config, &io);
    if (err == ESP_OK) {
        err = esp_lcd_panel_io_rx_param(io, (0x0Bu << 24) | (0x04u << 8), id, sizeof(id));
        esp_err_t deleted = esp_lcd_panel_io_del(io);
        if (err == ESP_OK) {
            err = deleted;
        }
    }
    esp_board_periph_unref_handle(probe->peripheral_name);
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI("hg.bmgr.panel", "ST77916 panel ID %02x %02x %02x %02x", id[0], id[1], id[2], id[3]);
    if (id[0] != 0 || id[2] != 0x7f || id[3] != 0x7f || (id[1] != 0x7f && id[1] != 0x02)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    bool *newer = malloc(sizeof(*newer));
    if (!newer) {
        return ESP_ERR_NO_MEM;
    }
    *newer = id[1] == 0x02;
    *out = newer;
    return ESP_OK;
}

static int panel_id_deinit(void *handle)
{
    free(handle);
    return ESP_OK;
}

CUSTOM_DEVICE_IMPLEMENT(panel_id, panel_id_init, panel_id_deinit);

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *out)
{
    void *handle = NULL;
    esp_err_t err = esp_board_device_get_handle("panel_id", &handle);
    if (err != ESP_OK) {
        return err;
    }
    return hg_bmgr_new_ws185_st77916(io, config, *(bool *)handle, out);
}
