#include "port.hpp"

#include <bit>

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "esp_board_manager.h"
#if CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT
#include "periph_adc.h"
#endif
#if CONFIG_ESP_BOARD_PERIPH_GPIO_SUPPORT
#include "periph_gpio.h"
#endif

#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {

#if HG_HAS_CUSTOM_LATCH_POWER
bool LatchPower::begin() {
  cfg_ = bmgr_config<dev_custom_latch_power_config_t>("latch_power");
  if (!cfg_) return false;
  // Keep the supply asserted before starting the ADC or bringing up networking.
#if CONFIG_ESP_BOARD_PERIPH_GPIO_SUPPORT
  if (cfg_->enable_periph && *cfg_->enable_periph) {
    const auto* gpio = bmgr_periph_config<periph_gpio_config_t>(cfg_->enable_periph);
    if (!gpio) return false;
    const uint64_t mask = gpio->gpio_config.pin_bit_mask;
    // Set the native output latch before BMGR switches the pin to output.
    // A virtual pin is already configured by the expander it belongs to.
    if (std::has_single_bit(mask)) {
      const int pin = std::countr_zero(mask);
      if (GPIO_IS_VALID_OUTPUT_GPIO(pin) &&
          gpio_set_level(static_cast<gpio_num_t>(pin), cfg_->enable_active_high) != ESP_OK) return false;
    }
  }
#endif
  enable_pin_ = bmgr_gpio_pin(cfg_->enable_periph);
  if (cfg_->enable_periph && *cfg_->enable_periph && enable_pin_ < 0) return false;
  if (enable_pin_ >= 0 && gpio_set_level(static_cast<gpio_num_t>(enable_pin_), cfg_->enable_active_high) != ESP_OK) {
    return false;
  }
  if (can_power_off() && enable_pin_ < 0 && !bmgr_expander_begin()) return false;

  key_pin_ = bmgr_gpio_pin(cfg_->key_periph);
  charge_pin_ = bmgr_gpio_pin(cfg_->charge_periph);
  curve_ = bmgr_parse_battery_curve(cfg_->battery_curve);
  if (cfg_->adc_gpio < 0) return true;

  battery_mv_ = bmgr_extra<decltype(battery_mv_)>("latch_power_battery_mv");
  if (battery_mv_) {
    battery_handle_ = bmgr_device("latch_power");
    return battery_handle_ || can_power_off();
  }

#if CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT && ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  const auto* config = bmgr_periph_config<periph_adc_config_t>(cfg_->adc_periph);
  if (config && config->role == ESP_BOARD_PERIPH_ROLE_ONESHOT && cfg_->sample_count > 0 &&
      cfg_->adc_divider_num > 0 && cfg_->adc_divider_den > 0) {
    const auto* adc = bmgr_periph<periph_adc_handle_t>(cfg_->adc_periph);
    adc_ = adc ? adc->oneshot : nullptr;
    if (adc_) {
      const auto& oneshot = config->cfg.oneshot;
      channel_ = oneshot.channel_id;
      adc_cali_curve_fitting_config_t calibration{};
      calibration.unit_id = oneshot.unit_cfg.unit_id;
      calibration.chan = channel_;
      calibration.atten = oneshot.chan_cfg.atten;
      calibration.bitwidth = oneshot.chan_cfg.bitwidth;
      if (adc_cali_create_scheme_curve_fitting(&calibration, &calibration_) != ESP_OK) calibration_ = nullptr;
    }
  }
#endif
  ESP_LOGI("hg.power", "ADC battery voltage %s", calibration_ ? "ready" : "unavailable");
  return adc_ || can_power_off() || charge_pin_ >= 0 || usb_external_power();
}

std::optional<hg::PowerStatus> LatchPower::read() {
  hg::PowerStatus status;
  if (charge_pin_ >= 0) status.charging = charging_signal();
  status.external_power = external_power();
  if (battery_handle_) {
    uint16_t mv = 0;
    const esp_err_t err = battery_mv_(battery_handle_, &mv);
    if (err == ESP_OK) status.battery_mv = mv;
    else if (err != ESP_ERR_NOT_SUPPORTED && err != ESP_ERR_NOT_FOUND) return std::nullopt;
  } else if (calibration_) {
    int total = 0;
    for (int i = 0; i < cfg_->sample_count; ++i) {
      int raw = 0;
      if (adc_oneshot_read(adc_, channel_, &raw) != ESP_OK) return std::nullopt;
      total += raw;
    }
    int mv = 0;
    if (adc_cali_raw_to_voltage(calibration_, total / cfg_->sample_count, &mv) != ESP_OK) return std::nullopt;
    const int battery_mv = mv * cfg_->adc_divider_num / cfg_->adc_divider_den;
    if (mv >= 0 && battery_mv <= cfg_->max_battery_mv) status.battery_mv = battery_mv;
  }
  const auto curve = bmgr_curve_view(curve_);
  if (curve && status.battery_mv) status.battery_percent = hg::percent_on_curve(curve, *status.battery_mv);
  return status;
}

bool LatchPower::charging_signal() const {
  return gpio_get_level(static_cast<gpio_num_t>(charge_pin_)) == cfg_->charge_active_high;
}

std::optional<bool> LatchPower::external_power() {
  if (!usb_external_power()) return std::nullopt;
  return (charge_pin_ >= 0 && charging_signal()) || usb_serial_jtag_is_connected();
}

bool LatchPower::usb_external_power() const { return cfg_ && cfg_->usb_external_power; }

bool LatchPower::has_wake_key() const { return key_pin_ >= 0; }

// Polled every ~100 ms by the app. A release before the hold time is a press;
// reaching it powers off once, and the release that follows is not a press.
bool LatchPower::take_key_press() {
  if (!has_wake_key()) return false;
  const bool down = (gpio_get_level(static_cast<gpio_num_t>(key_pin_)) != 0) != cfg_->key_active_low;
  const int64_t now_ms = esp_timer_get_time() / 1000;
  if (down && !key_down_) {
    key_down_ = true;
    key_held_ = false;
    key_since_ms_ = now_ms;
    return false;
  }
  if (down && !key_held_ && can_power_off() && now_ms - key_since_ms_ >= cfg_->key_hold_ms) {
    key_held_ = true;
    ESP_LOGI("hg.power", "power key held: power off");
    power_off();
    return true;  // still running on USB: the screen goes dark as a sign
  }
  if (!down && key_down_) {
    key_down_ = false;
    return !key_held_;
  }
  return false;
}

bool LatchPower::can_power_off() const { return cfg_ && cfg_->power_off_supported; }

bool LatchPower::power_off() {
  if (!can_power_off()) return false;
  if (enable_pin_ < 0) return bmgr_expander_power_off();
  return gpio_set_level(static_cast<gpio_num_t>(enable_pin_), !cfg_->enable_active_high) == ESP_OK;
}
#endif

}  // namespace hgp
