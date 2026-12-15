// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-FileCopyrightText: 2021 M5Stack
// SPDX-License-Identifier: MIT
// GPIO transport from Hermes main/port_display.cpp. The register probe follows
// M5GFX 28d47949bdc84f30881623476f555398e2194313, board_registry.inl and
// probe_hardware.inl. Unknown LCD signatures remain unknown.
#include <cstdint>
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "panel_probe.h"

namespace {

class ProbeGpio {
 public:
    ProbeGpio(int cs, int dc, int clk, int mosi)
        : cs_(static_cast<gpio_num_t>(cs)), dc_(static_cast<gpio_num_t>(dc)),
          clk_(static_cast<gpio_num_t>(clk)), mosi_(static_cast<gpio_num_t>(mosi)) {}

    bool begin()
    {
        const gpio_num_t pins[] = {cs_, dc_, clk_, mosi_};
        for (gpio_num_t pin : pins) {
            if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
                return false;
            }
        }
        for (gpio_num_t pin : pins) {
            record(gpio_set_level(pin, pin == cs_));
            record(gpio_set_direction(pin, GPIO_MODE_OUTPUT));
        }
        return ok();
    }

    void cs(bool high) { record(gpio_set_level(cs_, high)); }
    void dc(bool high) { record(gpio_set_level(dc_, high)); }
    void sclk(bool high) { record(gpio_set_level(clk_, high)); }
    void data(bool high) { record(gpio_set_level(mosi_, high)); }
    void input(bool enabled) { record(gpio_set_direction(mosi_, enabled ? GPIO_MODE_INPUT : GPIO_MODE_OUTPUT)); }
    bool sample() const { return gpio_get_level(mosi_); }
    void delay() const { esp_rom_delay_us(1); }
    bool ok() const { return valid_; }

 private:
    void record(esp_err_t err) { valid_ = valid_ && err == ESP_OK; }

    gpio_num_t cs_, dc_, clk_, mosi_;
    bool valid_ = true;
};

// Mode-0, 3-wire probe before the hardware SPI bus owns the pins.
// The panel releases SDA on the rising edge, so sample while SCLK is low.
class ProbeWire {
 public:
    explicit ProbeWire(ProbeGpio& gpio) : gpio_(gpio) {}

    bool write(uint8_t cmd, const uint8_t* data, unsigned size)
    {
        if (!gpio_.ok()) {
            return false;
        }
        gpio_.input(false);
        gpio_.cs(false);
        gpio_.dc(false);
        send(cmd);
        gpio_.dc(true);
        for (unsigned i = 0; i < size; ++i) {
            send(data[i]);
        }
        gpio_.dc(false);
        send(0);  // End the write with NOP before raising CS.
        gpio_.cs(true);
        return gpio_.ok();
    }

    bool read(uint8_t cmd, uint8_t index, uint8_t& value)
    {
        const uint8_t select = 0x10 | index;
        if (!write(0xd9, &select, 1)) {
            return false;
        }
        gpio_.cs(false);
        gpio_.dc(false);
        send(cmd);
        gpio_.dc(true);
        gpio_.input(true);
        clock();  // Dummy bit.
        uint8_t raw = 0;
        for (int bit = 0; bit < 8; ++bit) {
            gpio_.delay();
            raw = static_cast<uint8_t>((raw << 1) | gpio_.sample());
            gpio_.sclk(true);
            gpio_.delay();
            gpio_.sclk(false);
        }
        gpio_.cs(true);
        gpio_.data(false);
        gpio_.input(false);
        gpio_.dc(false);
        send(0);  // End the read with NOP after raising CS.
        if (!gpio_.ok()) {
            return false;
        }
        value = (raw >> 1) & 0x7f;
        return true;
    }

 private:
    void clock()
    {
        gpio_.delay();
        gpio_.sclk(true);
        gpio_.delay();
        gpio_.sclk(false);
        gpio_.delay();
    }

    void send(uint8_t value)
    {
        for (int bit = 7; bit >= 0; --bit) {
            gpio_.data((value >> bit) & 1);
            clock();
        }
    }

    ProbeGpio& gpio_;
};

}  // namespace

cores3_lcd_variant_t cores3_detect_lcd_registers(int cs, int dc, int clk, int mosi)
{
    ProbeGpio gpio(cs, dc, clk, mosi);
    if (!gpio.begin()) {
        return CORES3_LCD_UNKNOWN;
    }
    ProbeWire wire(gpio);
    const uint8_t zero = 0, one = 1, cb = 0x1c;
    uint8_t dd_read = 0, cb_read = 0;
    const bool e_read = wire.write(0xd9, &zero, 1) && wire.write(0xdd, &one, 1) &&
                        wire.write(0xcb, &cb, 1) && wire.read(0xdd, 1, dd_read) &&
                        wire.read(0xcb, 1, cb_read);
    if (!wire.write(0xd9, &zero, 1)) {
        return CORES3_LCD_UNKNOWN;
    }
    if (e_read && dd_read == 1 && cb_read == 0x1c) {
        return CORES3_LCD_ILI9342E;
    }
    const uint8_t c_key[] = {0xff, 0x93, 0x42};
    uint8_t id_high = 0, id_low = 0;
    const bool c_read = wire.write(0xc8, c_key, sizeof(c_key)) &&
                        wire.read(0xd3, 2, id_high) && wire.read(0xd3, 3, id_low);
    if (!wire.write(0xd9, &zero, 1)) {
        return CORES3_LCD_UNKNOWN;
    }
    return c_read && id_high == (0x93 & 0x7f) && id_low == 0x42
        ? CORES3_LCD_ILI9342C : CORES3_LCD_UNKNOWN;
}
