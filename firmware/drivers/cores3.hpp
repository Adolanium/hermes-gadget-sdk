#pragma once

#include <cstdint>
#include <functional>
#include <utility>

namespace hg {

// CoreS3's AXP2101 rails and AW9523B reset lines. Register accesses are supplied
// by the port so sequencing and preservation of unrelated outputs can be tested.
class CoreS3Control {
 public:
  using Read = std::function<bool(uint8_t, uint8_t, uint8_t&)>;
  using Write = std::function<bool(uint8_t, uint8_t, uint8_t)>;
  using Delay = std::function<void(uint32_t)>;
  struct RuntimeConfig {
    uint8_t pmic_address;
    uint8_t expander_address;
    uint16_t backlight_min_mv;
    uint16_t backlight_max_mv;
    uint16_t camera_avdd_mv;
    uint8_t camera_power_mask;
    uint8_t camera_reset_mask;
    uint8_t camera_reset_ms;
    uint8_t camera_settle_ms;
  };
  CoreS3Control(Read read, Write write, Delay delay,
               RuntimeConfig config = {0x34, 0x58, 2500, 3300, 3300, 0x34, 0x01, 10, 100})
      : read_(std::move(read)), write_(std::move(write)), delay_(std::move(delay)), cfg_(config) {}
  bool begin();
  bool set_brightness(uint8_t percent);
  // The GC0308's reset/enable sits on AW9523B P1_0 (M5Stack: "GC0308 CAM_RST").
  // Drive it low so the sensor is held, then release it; unrelated P1 outputs
  // keep their state through the masked writes.
  bool camera_power(bool on);
  // The camera's own rails off: ALDO3 (the camera's 3.3 V, register 0x94) and
  // the ALDO3/BLDO1/BLDO2 enable bits camera_power(true) set. Everything else
  // on those registers — the amp's and microphones' rails — stays as it is.
  bool camera_rails_off();

 private:
  bool change(uint8_t address, uint8_t reg, uint8_t mask, uint8_t value);
  Read read_;
  Write write_;
  Delay delay_;
  RuntimeConfig cfg_;
};

}  // namespace hg
