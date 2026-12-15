#include "port.hpp"

#include "esp_log.h"
#include "freertos/task.h"

#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {

#if HG_HAS_CUSTOM_M5_STICKS3
bool StickS3Board::begin() {
  const auto* cfg = bmgr_config<dev_custom_m5_sticks3_config_t>("m5_sticks3");
  if (!cfg) return false;
  pm1_ = bmgr_existing_i2c("m5_sticks3", "m5_sticks3_pm1");
  if (!pm1_) return false;

  hg::StickS3Control::PinConfig pins{};
  pins.lcd_enable_bit = cfg->lcd_enable_bit;
  pins.amp_enable_bit = cfg->amp_enable_bit;
  pins.charge_status_bit = cfg->charge_status_bit;
  pins.charge_active_low = cfg->charge_active_low;
  pins.lcd_settle_ms = cfg->lcd_settle_ms;
  control_ = std::make_unique<hg::StickS3Control>(
      [this](uint8_t reg, uint8_t* data, size_t size) {
        return i2c_master_transmit_receive(pm1_, &reg, 1, data, size, 50) == ESP_OK;
      },
      [this](uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(pm1_, data, sizeof(data), 50) == ESP_OK;
      },
      [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }, pins);
  bmgr_bind_speaker_pa(this, [](void* context, bool on) { static_cast<StickS3Board*>(context)->set_amplifier(on); });
  return true;
}

void StickS3Board::set_amplifier(bool on) {
  if (control_ && !control_->set_amplifier(on)) ESP_LOGW("hg.sticks3", "amplifier switch failed");
}
#endif

}  // namespace hgp
