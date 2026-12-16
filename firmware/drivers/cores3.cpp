#include "cores3.hpp"

#include <algorithm>

namespace hg {
namespace {
constexpr uint8_t ldo_voltage_code(uint16_t mv) { return (mv - 500) / 100; }
}

bool CoreS3Control::change(uint8_t address, uint8_t reg, uint8_t mask, uint8_t value) {
  uint8_t previous;
  return read_(address, reg, previous) &&
         write_(address, reg, static_cast<uint8_t>((previous & ~mask) | (value & mask)));
}

bool CoreS3Control::begin() {
  const uint8_t pmic = cfg_.pmic_address, expander = cfg_.expander_address;
  // ALDO1 powers the amplifier logic at 1.8 V; ALDO2 powers microphones at
  // 3.3 V. Camera, SD, charger and external USB/bus-output settings stay intact.
  if (!change(pmic, 0x92, 0x1f, 13) || !change(pmic, 0x93, 0x1f, 28) ||
      !change(pmic, 0x90, 0x03, 0x03)) return false;
  // Configure just touch/amp reset (P0_0/P0_2), LCD reset (P1_1), and
  // the onboard 5 V boost enable (P1_7). Keep reset low while switching modes.
  if (!change(expander, 0x02, 0x05, 0x00) || !change(expander, 0x03, 0x82, 0x80) ||
      !change(expander, 0x12, 0x05, 0x05) || !change(expander, 0x13, 0x82, 0x82) ||
      !change(expander, 0x11, 0x10, 0x10) ||
      !change(expander, 0x04, 0x05, 0x00) || !change(expander, 0x05, 0x82, 0x00)) return false;
  delay_(10);
  if (!change(expander, 0x02, 0x05, 0x05) || !change(expander, 0x03, 0x02, 0x02)) return false;
  delay_(300);
  return set_brightness(0);
}

bool CoreS3Control::set_brightness(uint8_t percent) {
  // DLDO1's 2.5–3.3 V range controls the backlight. Zero disables this rail.
  if (!percent) return change(cfg_.pmic_address, 0x90, 0x80, 0);
  const uint16_t mv = cfg_.backlight_min_mv +
                     std::min<uint8_t>(percent, 100) * (cfg_.backlight_max_mv - cfg_.backlight_min_mv) / 100;
  return change(cfg_.pmic_address, 0x99, 0x1f, ldo_voltage_code(mv)) && change(cfg_.pmic_address, 0x90, 0x80, 0x80);
}

bool CoreS3Control::camera_power(bool on) {
  // The camera sits on ALDO3 at 3.3 V (register 0x94), which begin() does not
  // enable — with the rail off the sensor never answers its probe (found on
  // #293: 0x21 missing from the diag scan and the ID read returning garbage;
  // enabling ALDO3 + BLDO1/BLDO2 restored the probe in one step, exactly like
  // esp-bsp's CoreS3 camera bring-up). Rails first, then the reset pulse.
  // Off only holds the sensor in reset; it leaves the rails as they are.
  const uint8_t power = cfg_.camera_power_mask, reset = cfg_.camera_reset_mask;
  if (!power || !reset) return false;
  if (on && (!change(cfg_.pmic_address, 0x94, 0x1f, ldo_voltage_code(cfg_.camera_avdd_mv)) ||
             !change(cfg_.pmic_address, 0x90, power, power))) return false;
  if (!change(cfg_.expander_address, 0x03, reset, 0) || !change(cfg_.expander_address, 0x05, reset, 0)) return false;
  if (!on) return true;
  delay_(cfg_.camera_reset_ms);
  if (!change(cfg_.expander_address, 0x03, reset, reset)) return false;
  delay_(cfg_.camera_settle_ms);
  return true;
}

bool CoreS3Control::camera_rails_off() {
  // Stopping the camera pipeline (the camera mode closes; 60 s pass after the
  // last capture): the ribbon's power goes off so the sensor and the proximity
  // sensor draw nothing. Only what camera_power(true) put up comes down; every
  // other bit of 0x90 (the amp, the microphones) and every other rail stays.
  if (!cfg_.camera_power_mask || !cfg_.camera_reset_mask) return false;
  if (!change(cfg_.pmic_address, 0x94, 0x1f, 0x00)) return false;
  return change(cfg_.pmic_address, 0x90, cfg_.camera_power_mask, 0x00);
}

}  // namespace hg
