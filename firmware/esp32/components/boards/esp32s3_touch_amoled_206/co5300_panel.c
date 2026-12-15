// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"

typedef struct {
    uint8_t cmd;
    uint8_t data[4];
    uint8_t len;
    uint16_t delay_ms;
} hg_bmgr_co5300_cmd_t;

/* The original Hermes panel sequence. See NOTICE for hardware attribution. */
static const hg_bmgr_co5300_cmd_t kHgCo5300Init410[] = {
    {0xFE, {0x00}, 1, 0},
    {0xC4, {0x80}, 1, 0},
    {0x3A, {0x55}, 1, 0},  // 16 bits per pixel
    {0x35, {0x00}, 1, 0},  // tearing effect line on
    {0x53, {0x20}, 1, 0},  // brightness control on
    {0x51, {0xFF}, 1, 0},  // brightness
    {0x63, {0xFF}, 1, 0},
    {0x2A, {0x00, 0x16, 0x01, 0xAF}, 4, 0},
    {0x2B, {0x00, 0x00, 0x01, 0xF5}, 4, 0},
    {0x11, {0}, 0, 120},  // sleep out
    {0x29, {0}, 0, 0},    // display on
};

typedef struct {
    /* The public interface is the first member, so callbacks can recover the state. */
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int width;
    int height;
    int gap_x;
    int gap_y;
    gpio_num_t reset;
    bool reset_active_high;
    bool display_on;
} hg_bmgr_co5300_t;

static esp_err_t hg_co5300_command(hg_bmgr_co5300_t *panel, uint8_t cmd,
                                         const uint8_t *data, size_t len)
{
    return esp_lcd_panel_io_tx_param(panel->io, (0x02u << 24) | ((uint32_t)cmd << 8),
                                    data, len);
}

static esp_err_t hg_co5300_reset(esp_lcd_panel_t *base)
{
    hg_bmgr_co5300_t *panel = (hg_bmgr_co5300_t *)base;
    if (panel->reset == GPIO_NUM_NC) {
        return ESP_OK;  /* This board resets the glass through its expander. */
    }
    esp_err_t err = gpio_set_level(panel->reset, panel->reset_active_high);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    err = gpio_set_level(panel->reset, !panel->reset_active_high);
    vTaskDelay(pdMS_TO_TICKS(150));
    panel->display_on = false;
    return err;
}

static esp_err_t hg_co5300_write_window(hg_bmgr_co5300_t *panel, int x0, int y0,
                                      int x1, int y1, const void *pixels)
{
    if ((x0 | x1 | y0 | y1) & 1) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t cols[] = {x0 >> 8, x0, (x1 - 1) >> 8, x1 - 1};
    const uint8_t rows[] = {y0 >> 8, y0, (y1 - 1) >> 8, y1 - 1};
    esp_err_t err = hg_co5300_command(panel, 0x2A, cols, sizeof(cols));
    if (err == ESP_OK) {
        err = hg_co5300_command(panel, 0x2B, rows, sizeof(rows));
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_io_tx_color(panel->io, (0x32u << 24) | (0x2Cu << 8),
                                        pixels, (size_t)(x1 - x0) * (y1 - y0) * 2);
    }
    return err;
}

static esp_err_t hg_co5300_blank_margins(hg_bmgr_co5300_t *panel)
{
    const int gap = panel->gap_y;
    const int x = panel->gap_x;
    void *pixels = heap_caps_calloc((size_t)panel->width * gap, sizeof(uint16_t),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!pixels) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = hg_co5300_write_window(panel, x, 0, x + panel->width, gap, pixels);
    if (err == ESP_OK) {
        const int bottom = gap + panel->height;
        err = hg_co5300_write_window(panel, x, bottom, x + panel->width, bottom + gap, pixels);
    }
    /* SPI IO drains its color transactions before executing a parameter transfer.
     * A command-free transfer drains the bottom margin without touching the glass.
     */
    esp_err_t drained = esp_lcd_panel_io_tx_param(panel->io, -1, NULL, 0);
    free(pixels);
    return err == ESP_OK ? drained : err;
}

static esp_err_t hg_co5300_init(esp_lcd_panel_t *base)
{
    hg_bmgr_co5300_t *panel = (hg_bmgr_co5300_t *)base;
    for (size_t i = 0; i < sizeof(kHgCo5300Init410) / sizeof(kHgCo5300Init410[0]); ++i) {
        const hg_bmgr_co5300_cmd_t *cmd = &kHgCo5300Init410[i];
        esp_err_t err = hg_co5300_command(panel, cmd->cmd, cmd->data, cmd->len);
        if (err != ESP_OK) {
            return err;
        }
        if (cmd->cmd == 0x29) {
            panel->display_on = true;
        }
        if (cmd->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(cmd->delay_ms));
        }
    }
    return hg_co5300_blank_margins(panel);
}

static esp_err_t hg_co5300_draw(esp_lcd_panel_t *base, int x0, int y0, int x1, int y1,
                               const void *pixels)
{
    hg_bmgr_co5300_t *panel = (hg_bmgr_co5300_t *)base;
    if (!pixels || x0 < 0 || y0 < 0 || x0 >= x1 || y0 >= y1 ||
            x1 > panel->width || y1 > panel->height) {
        return ESP_ERR_INVALID_ARG;
    }
    return hg_co5300_write_window(panel, x0 + panel->gap_x, y0 + panel->gap_y,
                                  x1 + panel->gap_x, y1 + panel->gap_y, pixels);
}

static esp_err_t hg_co5300_display_on_off(esp_lcd_panel_t *base, bool on)
{
    hg_bmgr_co5300_t *panel = (hg_bmgr_co5300_t *)base;
    if (panel->display_on == on) {
        return ESP_OK;
    }
    esp_err_t err = hg_co5300_command(panel, on ? 0x29 : 0x28, NULL, 0);
    if (err == ESP_OK) {
        panel->display_on = on;
    }
    return err;
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
static esp_err_t hg_co5300_brightness(esp_lcd_panel_t *base, int brightness)
{
    if (brightness < 0 || brightness > UINT8_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t value = brightness;
    return hg_co5300_command((hg_bmgr_co5300_t *)base, 0x51, &value, 1);
}
#endif

/* MADCTL is fixed by each board's table. BMGR's default transform is a no-op. */
static esp_err_t hg_co5300_mirror(esp_lcd_panel_t *base, bool x, bool y)
{
    (void)base;
    return x || y ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

static esp_err_t hg_co5300_swap_xy(esp_lcd_panel_t *base, bool swap)
{
    (void)base;
    return swap ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

static esp_err_t hg_co5300_del(esp_lcd_panel_t *base)
{
    hg_bmgr_co5300_t *panel = (hg_bmgr_co5300_t *)base;
    if (panel->reset != GPIO_NUM_NC) {
        gpio_reset_pin(panel->reset);
    }
    free(panel);
    return ESP_OK;  /* BMGR owns and deletes the panel IO. */
}

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *out)
{
    if (!io || !config || !out || config->bits_per_pixel != 16) {
        return ESP_ERR_INVALID_ARG;
    }
    hg_bmgr_co5300_t *panel = calloc(1, sizeof(*panel));
    if (!panel) {
        return ESP_ERR_NO_MEM;
    }
    panel->io = io;
    panel->width = 410;
    panel->height = 486;
    panel->gap_x = 22;
    panel->gap_y = 8;
    panel->reset = config->reset_gpio_num;
    panel->reset_active_high = config->flags.reset_active_high;
    if (panel->reset != GPIO_NUM_NC) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(panel->reset)) {
            free(panel);
            return ESP_ERR_INVALID_ARG;
        }
        const gpio_config_t reset = {
            .pin_bit_mask = UINT64_C(1) << panel->reset,
            .mode = GPIO_MODE_OUTPUT,
        };
        esp_err_t err = gpio_config(&reset);
        if (err != ESP_OK) {
            free(panel);
            return err;
        }
    }
    panel->base = (esp_lcd_panel_t) {
        .reset = hg_co5300_reset,
        .init = hg_co5300_init,
        .del = hg_co5300_del,
        .draw_bitmap = hg_co5300_draw,
        .mirror = hg_co5300_mirror,
        .swap_xy = hg_co5300_swap_xy,
        .disp_on_off = hg_co5300_display_on_off,
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
        .set_brightness = hg_co5300_brightness,
#endif
    };
    *out = &panel->base;
    return ESP_OK;
}
