#include "port.hpp"

#include "freertos/task.h"

#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {

#if HG_HAS_CUSTOM_M5_CORES3
namespace {
constexpr const char* kDevice = "m5_cores3";
hg::CoreS3Control* cores3_control = nullptr;
}  // namespace

bool CoreS3Board::begin() {
  const auto* cfg = bmgr_config<dev_custom_m5_cores3_config_t>(kDevice);
  if (!cfg || cfg->backlight_min_mv < 500 || cfg->backlight_max_mv > 3600 ||
      cfg->backlight_min_mv > cfg->backlight_max_mv) return false;
  pmic_ = bmgr_existing_i2c(kDevice, "m5_cores3_axp");
  expander_ = bmgr_existing_i2c(kDevice, "m5_cores3_expander");
  if (!pmic_ || !expander_) return false;

  hg::CoreS3Control::RuntimeConfig control{};
  control.pmic_address = cfg->axp_addr;
  control.expander_address = cfg->aw9523_addr;
  control.backlight_min_mv = cfg->backlight_min_mv;
  control.backlight_max_mv = cfg->backlight_max_mv;
#if HG_HAS_CUSTOM_HG_CAMERA
  const auto* camera = bmgr_config<dev_custom_hg_camera_config_t>("hg_camera");
  if (camera && cfg->camera_enable_bit >= 8 && cfg->camera_enable_bit < 16 &&
      camera->avdd_mv >= 500 && camera->avdd_mv <= 3600) {
    control.camera_avdd_mv = camera->avdd_mv;
    control.camera_power_mask = camera->power_enable_mask;
    control.camera_reset_mask = 1u << (cfg->camera_enable_bit - 8);
    control.camera_reset_ms = camera->reset_pulse_ms;
    control.camera_settle_ms = camera->power_settle_ms;
  }
#endif
  control_ = std::make_unique<hg::CoreS3Control>(
      [this, pmic_address = control.pmic_address](uint8_t address, uint8_t reg, uint8_t& value) {
        return i2c_master_transmit_receive(address == pmic_address ? pmic_ : expander_, &reg, 1, &value, 1, 50) == ESP_OK;
      },
      [this, pmic_address = control.pmic_address](uint8_t address, uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(address == pmic_address ? pmic_ : expander_, data, sizeof(data), 50) == ESP_OK;
      },
      [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }, control);
  cores3_control = control_.get();
  // BMGR's m5_cores3 device performed the rail and reset sequence.
  return true;
}

bool CoreS3Board::camera_power(bool on) {
  return control_ && control_->camera_power(on);
}

bool CoreS3Board::camera_rails_off() {
  return control_ && control_->camera_rails_off();
}
#endif

esp_err_t bmgr_cores3_backlight(uint8_t percent) {
#if HG_HAS_CUSTOM_M5_CORES3
  if (!cores3_control) return ESP_ERR_INVALID_STATE;
  return cores3_control->set_brightness(percent) ? ESP_OK : ESP_FAIL;
#else
  (void)percent;
  return ESP_ERR_NOT_SUPPORTED;
#endif
}

bool bmgr_cores3_sd_power(bool on) {
#if HG_HAS_CUSTOM_M5_CORES3
  static const auto power = bmgr_extra<esp_err_t (*)(void*, bool)>("m5_cores3_sd_power");
  void* device = nullptr;
  return power && esp_board_manager_get_device_handle(kDevice, &device) == ESP_OK && device &&
         power(device, on) == ESP_OK;
#else
  (void)on;
  return false;
#endif
}

}  // namespace hgp
