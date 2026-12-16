// The motion task: reads the QMI8658 or BMI270 accelerometer at 10 Hz on its own device
// handle on the shared I2C bus, maps the axes into the device frame and keeps
// EMA-smoothed milli-g in atomics. It posts no events: a latest-value sensor at
// 10 Hz would only fill the event queue. The app task polls samples() and calls
// App::on_motion only when the count moved, so a sensor that stops answering
// goes stale in the core instead of repeating its last sample.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <cstring>

#include "esp_log.h"
#include "freertos/task.h"

#include "port_bmgr.hpp"
#include "port_bmgr_custom.hpp"

namespace hgp {
#if HG_HAS_CUSTOM_IMU
namespace {

const char* TAG = "hg.motion";
constexpr uint32_t kPeriodMs = 100;  // 10 Hz, inside the core's 5-25 Hz window

}  // namespace

bool MotionInput::begin() {
  cfg_ = bmgr_config<dev_custom_imu_config_t>("imu");
  if (!cfg_ || !cfg_->chip) return false;
  if (std::strcmp(cfg_->chip, "qmi8658") != 0 && std::strcmp(cfg_->chip, "bmi270") != 0) return false;
  for (const int axis : {cfg_->x_from, cfg_->y_from, cfg_->z_from}) {
    if (axis < 0 || axis > 2) return false;
  }
  for (const int sign : {cfg_->x_sign, cfg_->y_sign, cfg_->z_sign}) {
    if (sign != -1 && sign != 1) return false;
  }
  const bool factory = bmgr_extra<BmgrI2cDevice>("imu_i2c") != nullptr;
  dev_ = factory ? bmgr_existing_i2c("imu", "imu_i2c")
                 : bmgr_attach_i2c(cfg_->peripheral_name, cfg_->addr, cfg_->scl_speed_hz);
  if (!dev_) {
    ESP_LOGW(TAG, "no IMU at 0x%02x; face-down sleep stays off", cfg_->addr);
    return false;
  }
  if (!start_chip(!factory) || xTaskCreate(&MotionInput::task, "hg-motion", 3072, this, 5, nullptr) != pdPASS) {
    ESP_LOGW(TAG, "could not start %s motion input at 0x%02x; face-down sleep stays off", cfg_->chip, cfg_->addr);
    chip_.reset();
    bmi270_.reset();
    if (!factory) bmgr_detach_i2c(cfg_->peripheral_name, dev_);
    dev_ = nullptr;
    return false;
  }
  ESP_LOGI(TAG, "%s ready", chip_name());
  return true;
}

bool MotionInput::start_chip(bool configure) {
  const auto read = [this](uint8_t reg, uint8_t* data, size_t size) {
    return i2c_master_transmit_receive(dev_, &reg, 1, data, size, 50) == ESP_OK;
  };
  // The reset's boot time. pdMS_TO_TICKS rounds down (one tick at 100 Hz)
  // and the current tick is partly gone: two more ticks make the wait at least `ms`.
  const auto delay = [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms) + 2); };
  if (std::strcmp(cfg_->chip, "bmi270") == 0) {
    bmi270_ = std::make_unique<hg::Bmi270>(
        read,
        [this](uint8_t reg, const uint8_t* data, size_t size) {
          uint8_t buf[hg::Bmi270::kBurst + 1];
          if (size > hg::Bmi270::kBurst) return false;
          buf[0] = reg;
          std::memcpy(buf + 1, data, size);
          return i2c_master_transmit(dev_, buf, size + 1, 50) == ESP_OK;
        },
        delay);
    return !configure || bmi270_->begin();
  }
  chip_ = std::make_unique<hg::Qmi8658>(
      read,
      [this](uint8_t reg, uint8_t value) {
        const uint8_t buf[2] = {reg, value};
        return i2c_master_transmit(dev_, buf, sizeof(buf), 50) == ESP_OK;
      },
      delay);
  return !configure || chip_->begin();
}

bool MotionInput::read_chip(int16_t mg[3]) {
  return bmi270_ ? bmi270_->read(mg) : chip_->read(mg);
}

void MotionInput::latest(int16_t& x, int16_t& y, int16_t& z) const {
  x = x_.load(std::memory_order_relaxed);
  y = y_.load(std::memory_order_relaxed);
  z = z_.load(std::memory_order_relaxed);
}

void MotionInput::task(void* arg) {
  auto* self = static_cast<MotionInput*>(arg);
  int32_t smooth[3] = {0, 0, 0};
  bool have = false;
  for (;;) {
    int16_t mg[3];
    if (self->read_chip(mg)) {
      const int16_t src[3] = {mg[0], mg[1], mg[2]};
      const int from[3] = {self->cfg_->x_from, self->cfg_->y_from, self->cfg_->z_from};
      const int sign[3] = {self->cfg_->x_sign, self->cfg_->y_sign, self->cfg_->z_sign};
      for (int i = 0; i < 3; ++i) {
        const int32_t mapped = src[from[i]] * sign[i];
        smooth[i] = have ? (smooth[i] + mapped) / 2 : mapped;  // EMA, alpha 0.5
      }
      self->x_.store(static_cast<int16_t>(smooth[0]), std::memory_order_relaxed);
      self->y_.store(static_cast<int16_t>(smooth[1]), std::memory_order_relaxed);
      self->z_.store(static_cast<int16_t>(smooth[2]), std::memory_order_relaxed);
      self->samples_.fetch_add(1, std::memory_order_release);  // publishes the sample above
      have = true;
    }  // a failed read skips the sample
    vTaskDelay(pdMS_TO_TICKS(kPeriodMs));
  }
}
#endif

}  // namespace hgp
