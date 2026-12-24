#include "bq27220.hpp"

namespace hg {
namespace {
// Standard commands, from TI's BQ27220 technical reference manual (SLUUBD4A).
constexpr uint8_t kVoltage = 0x08;         // mV
constexpr uint8_t kCurrent = 0x0C;         // signed mA, positive into the cell
constexpr uint8_t kStateOfCharge = 0x2C;   // percent of the full capacity
constexpr uint8_t kDesignCapacity = 0x3C;  // mAh

// The gauge's ROM default. A gauge still at it was never told its cell's
// capacity, so its percentage counts against the wrong size.
constexpr uint16_t kUnconfiguredMah = 3000;
// Current within this of zero is offset, not flow.
constexpr int16_t kIdleMa = 10;
// On USB the cell can still top up a load the supply can't carry, so a discharge alone
// doesn't mean unplugged. On the Waveshare S31 4.3C it reached 76 mA with USB connected,
// and ran at 419 to 441 mA without. Between the two limits the last answer stands.
constexpr int16_t kOnCellMa = -200, kOffCellMa = -100;
// Outside a single Li-ion cell's range the gauge is still starting.
constexpr uint16_t kMinCellMv = 2500, kMaxCellMv = 4500;
// No current after a charge means it ended only in a cell this full. Below it the board's load
// is taking all the supply gives.
constexpr uint16_t kFullMv = 4050;
}  // namespace

std::optional<bool> Bq27220::supply(int16_t ma) {
  if (ma <= kOnCellMa) on_cell_ = true;
  else if (ma > kOffCellMa) on_cell_ = false;
  // USB is known to be in while the cell charges, and stays known when that charge ends.
  if (ma > kIdleMa) on_usb_ = true;
  else if (ma < -kIdleMa || last_mv_ < kFullMv) on_usb_ = false;
  if (on_cell_) return false;
  if (on_usb_) return true;
  return std::nullopt;  // counts as plugged in
}

std::optional<bool> Bq27220::external_power() {
  uint16_t current;
  if (!present_ || !read_word_(kCurrent, current)) return std::nullopt;
  return supply(static_cast<int16_t>(current));
}

std::optional<PowerStatus> Bq27220::read() {
  const auto answers = probe_();
  present_ = answers == std::optional<bool>(true);
  if (!answers) return std::nullopt;
  PowerStatus out;
  out.battery_present = present_;
  if (!present_) {
    on_cell_ = on_usb_ = false;
    out.charging = false;
    return out;
  }

  uint16_t mv, current, design, soc;
  if (!read_word_(kVoltage, mv) || !read_word_(kCurrent, current) || !read_word_(kDesignCapacity, design) ||
      !read_word_(kStateOfCharge, soc))
    return std::nullopt;
  current_ma_ = static_cast<int16_t>(current);
  out.charging = current_ma_ > kIdleMa;
  last_mv_ = mv;
  out.external_power = supply(current_ma_);
  if (mv >= kMinCellMv && mv <= kMaxCellMv) {
    out.battery_mv = mv;
    // Without the cell's capacity there is no percentage: the core can estimate one from the
    // voltage (battery_estimate), and then knows that it isn't the gauge's.
    if (design != 0 && design != kUnconfiguredMah && soc <= 100) out.battery_percent = static_cast<uint8_t>(soc);
  }
  return out;
}

}  // namespace hg
