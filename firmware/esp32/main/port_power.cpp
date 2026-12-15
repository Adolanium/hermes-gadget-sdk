#include "port.hpp"

#include "esp_log.h"

#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {

#if HG_HAS_CUSTOM_PMIC_AXP2101 || HG_HAS_CUSTOM_M5_CORES3
bool AxpPower::begin() {
#if HG_HAS_CUSTOM_PMIC_AXP2101
  const auto* cfg = bmgr_config<dev_custom_pmic_axp2101_config_t>("pmic_axp2101");
  if (!cfg) return false;
  dev_ = bmgr_existing_i2c("pmic_axp2101", "pmic_axp2101_i2c");
#else
  dev_ = bmgr_existing_i2c("m5_cores3", "m5_cores3_axp");
#endif
  if (!dev_) return false;
  chip_ = std::make_unique<hg::Axp2101>(
      [this](uint8_t reg, uint8_t* data, size_t size) {
        return i2c_master_transmit_receive(dev_, &reg, 1, data, size, 50) == ESP_OK;
      },
      [this](uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(dev_, data, sizeof(data), 50) == ESP_OK;
      });
  if (!chip_->read()) {
    chip_.reset();
    dev_ = nullptr;
    return false;
  }
#if HG_HAS_CUSTOM_PMIC_AXP2101
  // The factory has set up the optional short-press interrupt and audio rail.
  const auto key_ready = bmgr_extra<bool (*)(void*)>("pmic_axp2101_key_ready");
  void* handle = nullptr;
  key_ = cfg->has_pwr_key && key_ready &&
         esp_board_manager_get_device_handle("pmic_axp2101", &handle) == ESP_OK && handle && key_ready(handle);
  discharge_curve_ = bmgr_parse_battery_curve(cfg->battery_curve);
  charge_curve_ = bmgr_parse_battery_curve(cfg->battery_charge_curve);
  const auto discharge = bmgr_curve_view(discharge_curve_);
  if (discharge) chip_->use_curves(discharge, bmgr_curve_view(charge_curve_));
#endif
  ESP_LOGI("hg.power", "AXP2101 reporting ready");
  return true;
}
#endif

}  // namespace hgp
