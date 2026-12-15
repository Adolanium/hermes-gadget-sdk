// SPDX-FileCopyrightText: 2026 Hermes Gadget SDK contributors
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <vector>

#include "driver/i2c_master.h"
#include "esp_err.h"

#include "esp_board_device.h"

#include "battery_curve.hpp"

namespace hgp {

template <typename Func>
Func bmgr_extra(const char* name) {
  void* entry = nullptr;
  return esp_board_extra_func_get(name, &entry) == 0 ? reinterpret_cast<Func>(entry) : nullptr;
}

// The bus is retained by BMGR. The caller owns the new device on this bus.
i2c_master_dev_handle_t bmgr_attach_i2c(const char* bus_name, uint8_t address, uint32_t frequency);
void bmgr_detach_i2c(const char* bus_name, i2c_master_dev_handle_t device);

using BmgrI2cDevice = i2c_master_dev_handle_t (*)(void* handle);
i2c_master_dev_handle_t bmgr_existing_i2c(const char* device, const char* getter);

// The points must outlive the battery gauge using the returned view.
std::vector<hg::CurvePoint> bmgr_parse_battery_curve(const char* text);
inline hg::Curve bmgr_curve_view(const std::vector<hg::CurvePoint>& points) {
  return {points.data(), points.size()};
}

int bmgr_gpio_pin(const char* peripheral);
using BmgrPaControl = void (*)(void* context, bool on);
void bmgr_bind_speaker_pa(void* context, BmgrPaControl control);

bool bmgr_expander_begin();
bool bmgr_expander_read(int pin, bool& high);
bool bmgr_expander_touch_active();
bool bmgr_expander_power_off();

esp_err_t bmgr_cores3_backlight(uint8_t percent);
bool bmgr_cores3_sd_power(bool on);

}  // namespace hgp
