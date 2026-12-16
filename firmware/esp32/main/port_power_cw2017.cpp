// The CW2017 fuel gauge on the FoloToy AI Passport, I2C 0x63 on the codec's bus.
// Read-only: the factory firmware wrote the 80-byte cell profile, and the chip
// keeps it, so the SOC register is trusted only when it reads plausible. Until
// the gauge has finished its first estimate it answers 0 or >100; the voltage
// curve then stands in, which is what every divider board here uses.
#include "port.hpp"

#include "driver/i2c_master.h"
#include "esp_log.h"

#include "hg/battery.hpp"
#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {

#if HG_HAS_CUSTOM_CW2017
namespace {
constexpr uint8_t kRegVersion = 0x00;
constexpr uint8_t kRegCell = 0x02;  // 14-bit, 312.5 uV per step
constexpr uint8_t kRegSoc = 0x04;   // whole percent
constexpr uint16_t kMvFloor = 2500;  // below this the chip is not ready, not the cell
}  // namespace

bool Cw2017Power::begin() {
  const auto* cfg = bmgr_config<dev_custom_cw2017_config_t>("cw2017");
  if (!cfg) return false;
  dev_ = bmgr_attach_i2c(cfg->peripheral_name, cfg->addr, cfg->scl_speed_hz);
  if (!dev_) return false;
  uint8_t version = 0;
  if (!regs(kRegVersion, &version, 1)) {
    bmgr_detach_i2c(cfg->peripheral_name, dev_);
    dev_ = nullptr;
    return false;
  }
  ESP_LOGI("hg.power", "CW2017 reporting version 0x%02X", version);
  return true;
}

bool Cw2017Power::regs(uint8_t reg, uint8_t* data, size_t size) {
  if (!dev_) return false;
  return i2c_master_transmit_receive(dev_, &reg, 1, data, size, 100) == ESP_OK;
}

std::optional<hg::PowerStatus> Cw2017Power::read() {
  uint8_t cell[2] = {};
  if (!regs(kRegCell, cell, sizeof(cell))) return std::nullopt;
  const uint16_t raw = static_cast<uint16_t>(((cell[0] << 8) | cell[1]) & 0x3FFF);
  const uint16_t mv = static_cast<uint16_t>((static_cast<uint32_t>(raw) * 3125u) / 10000u);
  // 0 mV on a powered board is the chip mid-estimate, not an empty cell.
  if (mv < kMvFloor) return std::nullopt;
  last_mv_ = mv;

  hg::PowerStatus status;
  status.battery_present = true;
  status.battery_mv = mv;
  uint8_t soc = 0;
  // Zero is the gauge's value before its first estimate, not an empty cell: take
  // the voltage curve then, as the header promises.
  if (regs(kRegSoc, &soc, 1) && soc > 0 && soc <= 100) {
    status.battery_percent = soc;
  } else {
    status.battery_percent = hg::estimate_liion_curve_percent(mv);
  }
  return status;
}
#endif

}  // namespace hgp
