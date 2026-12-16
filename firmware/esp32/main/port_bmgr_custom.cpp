// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
#include "port_bmgr_custom.hpp"

#include <charconv>
#include <cstring>

#include "esp_log.h"
#include "driver/gpio.h"

#include "esp_board_manager.h"
#if CONFIG_ESP_BOARD_PERIPH_GPIO_SUPPORT
#include "periph_gpio.h"
#endif
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
#include "dev_gpio_ctrl.h"
#endif
#if CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT
#include "esp_io_expander.h"
#endif

#include "port_bmgr.hpp"

namespace hgp {
namespace {

constexpr const char* TAG = "hg.bmgr.custom";
#if HG_HAS_CUSTOM_EXPANDER_CTRL
constexpr const char* kExpander = "expander_ctrl";
void* expander_control = nullptr;
#endif
void* pa_context = nullptr;
BmgrPaControl pa_control = nullptr;

#if CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT
esp_io_expander_handle_t gpio_expander() {
  static const auto expander = []() -> esp_io_expander_handle_t {
    auto* device = bmgr_has_device("gpio_expander", "gpio_expander")
                       ? static_cast<esp_io_expander_handle_t*>(bmgr_device("gpio_expander")) : nullptr;
    return device ? *device : nullptr;
  }();
  return expander;
}
#endif

}  // namespace

i2c_master_dev_handle_t bmgr_attach_i2c(const char* bus_name, uint8_t address, uint32_t frequency) {
  const auto bus = bmgr_i2c(bus_name);
  if (!bus) return nullptr;
  if (i2c_master_probe(bus, address, 50) == ESP_OK) {
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = frequency;
    i2c_master_dev_handle_t device = nullptr;
    if (i2c_master_bus_add_device(bus, &config, &device) == ESP_OK) return device;
  }
  esp_board_periph_unref_handle(bus_name);
  return nullptr;
}

void bmgr_detach_i2c(const char* bus_name, i2c_master_dev_handle_t device) {
  const esp_err_t removed = i2c_master_bus_rm_device(device);
  const esp_err_t released = removed == ESP_OK ? esp_board_periph_unref_handle(bus_name) : removed;
  if (released != ESP_OK) ESP_LOGW(TAG, "%s device cleanup failed: %s", bus_name, esp_err_to_name(released));
}

i2c_master_dev_handle_t bmgr_existing_i2c(const char* device, const char* getter) {
  const auto get_i2c = bmgr_extra<BmgrI2cDevice>(getter);
  void* handle = get_i2c ? bmgr_device(device) : nullptr;
  return handle ? get_i2c(handle) : nullptr;
}

std::vector<hg::CurvePoint> bmgr_parse_battery_curve(const char* text) {
  std::vector<hg::CurvePoint> points;
  if (!text || !*text) return points;
  const char* end = text + std::strlen(text);
  const auto parse = [&](const char*& start, auto& value) {
    const auto result = std::from_chars(start, end, value);
    start = result.ptr;
    return result.ec == std::errc{};
  };
  while (text < end) {
    uint16_t mv = 0;
    unsigned percent = 0;
    if (!parse(text, mv) || text == end || *text++ != ':' || !parse(text, percent) ||
        !mv || percent > 100 || (!points.empty() && (mv >= points.back().mv || percent > points.back().percent))) {
      break;
    }
    points.push_back({mv, static_cast<uint8_t>(percent)});
    if (text == end && points.size() >= 2) return points;
    if (text == end || *text++ != ',') break;
  }
  ESP_LOGW(TAG, "invalid battery curve; default battery estimation will be used");
  return {};
}

int bmgr_gpio_pin(const char* peripheral) {
#if CONFIG_ESP_BOARD_PERIPH_GPIO_SUPPORT
  if (!peripheral || !*peripheral) return -1;
  const auto* gpio = bmgr_periph<periph_gpio_handle_t>(peripheral);
#if CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT
  if (gpio && gpio->gpio_num >= GPIO_NUM_MAX) gpio_expander();
#endif
  return gpio ? gpio->gpio_num : -1;
#else
  (void)peripheral;
  return -1;
#endif
}

bool bmgr_expander_begin() {
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  if (!expander_control) expander_control = bmgr_device(kExpander);
  return expander_control != nullptr;
#else
  return true;
#endif
}

bool bmgr_expander_read(int pin, bool& high) {
  if (pin < 0 || pin >= 32) return false;
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  static const auto read = bmgr_extra<esp_err_t (*)(void*, int, bool*)>("expander_ctrl_read");
  if (read) return expander_control && read(expander_control, pin, &high) == ESP_OK;
#endif
#if CONFIG_ESP_BOARD_DEV_GPIO_EXPANDER_SUPPORT
  const auto handle = gpio_expander();
  uint32_t level = 0;
  if (handle && esp_io_expander_get_level(handle, 1u << pin, &level) == ESP_OK) {
    high = level != 0;
    return true;
  }
#else
  (void)high;
#endif
  return false;
}

bool bmgr_expander_touch_active() {
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  static const auto* config = bmgr_config<dev_custom_expander_ctrl_config_t>(kExpander);
  if (config && config->touch_int_pin >= 0) {
    bool high = false;
    return bmgr_expander_read(config->touch_int_pin, high) && high != config->touch_int_active_low;
  }
#endif
  return true;
}

bool bmgr_expander_power_off() {
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  const auto power_off = bmgr_extra<esp_err_t (*)(void*)>("expander_ctrl_power_off");
  return expander_control && power_off && power_off(expander_control) == ESP_OK;
#else
  return false;
#endif
}

void bmgr_bind_speaker_pa(void* context, BmgrPaControl control) {
  pa_context = context;
  pa_control = control;
}

void bmgr_set_speaker_pa(bool on) {
  if (pa_control) {
    pa_control(pa_context, on);
    return;
  }
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
  struct GpioPa {
    const periph_gpio_handle_t* pin;
    const dev_gpio_ctrl_config_t* config;
  };
  static const auto gpio = []() -> GpioPa {
    for (const char* name : {"speaker_pa", "amp_enable"}) {
      if (!bmgr_has_device(name, "gpio_ctrl")) continue;
      const auto* config = bmgr_config<dev_gpio_ctrl_config_t>(name);
      const auto* pin = static_cast<const periph_gpio_handle_t*>(bmgr_device(name));
      if (config && pin) return {pin, config};
    }
    return {};
  }();
  if (!gpio.pin) return;
  const int level = on ? gpio.config->active_level : gpio.config->default_level;
  const esp_err_t err = gpio_set_level(gpio.pin->gpio_num, level);
  if (err != ESP_OK) ESP_LOGW(TAG, "%s update failed: %s", gpio.config->name, esp_err_to_name(err));
#else
  (void)on;
#endif
}

}  // namespace hgp
