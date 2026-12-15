// CrowPanel P4 power adapter for its STC8 battery companion. The driver maps
// only the existing Gadget PowerStatus fields.
#include "port.hpp"

#include "esp_log.h"

#include "port_bmgr.hpp"

namespace hgp {

#if HG_HAS_CUSTOM_STC8_BATTERY
Stc8Power::Stc8Power()
    : chip_([this](uint8_t reg, uint8_t& value) {
        if (!dev_) return false;
        return i2c_master_transmit_receive(dev_, &reg, 1, &value, 1, timeout_ms_) == ESP_OK;
      }) {}

bool Stc8Power::begin() {
  const auto* cfg = bmgr_config<dev_custom_stc8_battery_config_t>("stc8_battery");
  if (!cfg) return false;
  dev_ = static_cast<i2c_master_dev_handle_t>(bmgr_device("stc8_battery"));
  if (!dev_) return false;
  timeout_ms_ = cfg->timeout_ms;
  ESP_LOGI("hg.power", "STC8 battery interface ready");
  return true;
}

std::optional<hg::PowerStatus> Stc8Power::read() { return chip_.read(); }
#endif

}  // namespace hgp
