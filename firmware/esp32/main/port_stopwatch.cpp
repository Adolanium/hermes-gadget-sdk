#include "port.hpp"

#include "esp_log.h"
#include "freertos/task.h"

#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {
#if HG_HAS_CUSTOM_M5_STOPWATCH
namespace {
const char* TAG = "hg.stopwatch";

hg::StopWatchControl::Read reader(i2c_master_dev_handle_t* dev) {
  return [dev](uint8_t reg, uint8_t* data, size_t size) {
    return i2c_master_transmit_receive(*dev, &reg, 1, data, size, 50) == ESP_OK;
  };
}
}  // namespace

bool StopWatchBoard::begin() {
  const auto* cfg = bmgr_config<dev_custom_m5_stopwatch_config_t>("m5_stopwatch");
  if (!cfg || cfg->charge_status_bit < 0 || cfg->charge_status_bit >= 8) return false;
  pm1_ = bmgr_existing_i2c("m5_stopwatch", "m5_stopwatch_pm1");
  ioe_ = bmgr_existing_i2c("m5_stopwatch", "m5_stopwatch_ioe1");
  if (!pm1_ || !ioe_) return false;

  hg::StopWatchControl::RuntimeConfig runtime{};
  runtime.amp_enable_bit = cfg->amp_enable_bit;
  runtime.charge_status_bit = cfg->charge_status_bit;
  runtime.charge_active_low = cfg->charge_active_low;
  control_ = std::make_unique<hg::StopWatchControl>(
      hg::StopWatchControl::Chip{reader(&pm1_),
                                 [this](uint8_t reg, uint8_t value) {
                                   const uint8_t data[] = {reg, value};
                                   return i2c_master_transmit(pm1_, data, sizeof(data), 50) == ESP_OK;
                                 }},
      reader(&ioe_),
      [this](uint8_t reg, uint16_t value) {
        const uint8_t data[] = {reg, static_cast<uint8_t>(value & 0xFF), static_cast<uint8_t>(value >> 8)};
        return i2c_master_transmit(ioe_, data, sizeof(data), 50) == ESP_OK;
      },
      [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }, runtime);
  discharge_curve_ = bmgr_parse_battery_curve(cfg->battery_curve);
  charge_curve_ = bmgr_parse_battery_curve(cfg->battery_charge_curve);
  const auto discharge = bmgr_curve_view(discharge_curve_);
  if (discharge) control_->use_curves(discharge, bmgr_curve_view(charge_curve_));
  bmgr_bind_speaker_pa(this, [](void* context, bool on) { static_cast<StopWatchBoard*>(context)->set_amplifier(on); });
  return true;
}

void StopWatchBoard::set_amplifier(bool on) {
  if (control_ && !control_->set_amplifier(on)) ESP_LOGW(TAG, "amplifier switch failed");
}
#endif

}  // namespace hgp
