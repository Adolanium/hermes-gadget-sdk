#pragma once

#include <functional>
#include <utility>

#include "hg/hal.hpp"

namespace hg {

// Read-only TI BQ27220 fuel gauge. The cell powers the gauge, so without one it
// doesn't answer: that reads as "no battery", apart from a failed bus.
class Bq27220 final : public Power {
 public:
  static constexpr uint8_t kI2cAddress = 0x55;
  // Whether the gauge answers its address; nullopt when the bus itself failed.
  using Probe = std::function<std::optional<bool>()>;
  // One little-endian 16-bit standard command.
  using ReadWord = std::function<bool(uint8_t, uint16_t&)>;

  Bq27220(Probe probe, ReadWord read_word) : probe_(std::move(probe)), read_word_(std::move(read_word)) {}
  std::optional<PowerStatus> read() override;
  bool can_power_off() const override { return false; }
  bool power_off() override { return false; }
  std::optional<bool> external_power() override;
  // The last read()'s current in mA, positive into the cell.
  int16_t current_ma() const { return current_ma_; }

 private:
  std::optional<bool> supply(int16_t ma);
  Probe probe_;
  ReadWord read_word_;
  int16_t current_ma_ = 0;
  bool present_ = false;  // the last read() found the gauge
  bool on_cell_ = false;  // the cell runs the device (kOnCellMa, kOffCellMa)
  bool on_usb_ = false;   // the cell charges, or a charge just ended
  uint16_t last_mv_ = 0;
};

}  // namespace hg
