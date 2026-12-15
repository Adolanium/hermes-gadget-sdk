// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CORES3_LCD_UNKNOWN,
    CORES3_LCD_ILI9342C,
    CORES3_LCD_ILI9342E,
} cores3_lcd_variant_t;

cores3_lcd_variant_t cores3_detect_lcd_registers(int cs, int dc, int clk, int mosi);
cores3_lcd_variant_t cores3_board_lcd_variant(void);

#ifdef __cplusplus
}
#endif
