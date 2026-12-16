#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

#include "hg/hal.hpp"

namespace hg {

// StickS3's M5PM1 power manager. Its GPIO2 switches the LCD rail (L3B), its
// GPIO3 enables the AW8737 speaker amplifier, and its GPIO0 reads the charger's
// status (low while charging), so all three sit behind I2C rather than ESP32
// pins. It also measures the battery and can shut the device down. Register
// accesses are supplied by the port so sequencing and preservation of the
// other PM1 pins can be tested.
class StickS3Control final : public Power {
 public:
  using Read = std::function<bool(uint8_t, uint8_t*, size_t)>;
  using Write = std::function<bool(uint8_t, uint8_t)>;
  using Delay = std::function<void(uint32_t)>;
  struct PinConfig {
    uint8_t lcd_enable_bit;
    uint8_t amp_enable_bit;
    uint8_t charge_status_bit;
    bool charge_active_low;
    uint32_t lcd_settle_ms;
  };
  StickS3Control(Read read, Write write, Delay delay, PinConfig pins = {2, 3, 0, true, 100})
      : read_(std::move(read)), write_(std::move(write)), delay_(std::move(delay)), pins_(pins) {}
  bool begin();
  // Writes only on a change: the speaker task calls this for every chunk.
  bool set_amplifier(bool on);

  std::optional<PowerStatus> read() override;
  // The PM1's shutdown command (the vendor's powerOff()). The amplifier goes off first.
  bool power_off() override;
  std::optional<bool> external_power() override;

 private:
  bool change(uint8_t reg, uint8_t mask, uint8_t value);
  Read read_;
  Write write_;
  Delay delay_;
  PinConfig pins_;
  bool amplifier_ = false;
};

}  // namespace hg
