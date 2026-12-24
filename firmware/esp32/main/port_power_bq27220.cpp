// I2C adapter for the BQ27220 fuel gauge (drivers/bq27220.cpp) on the shared bus.
#include "port.hpp"

#include <cstdlib>
#include <string>

#include "esp_log.h"

namespace hgp {
namespace {
// "64%", or why there is none: the gauge was never told the cell's capacity.
std::string percent_text(const hg::PowerStatus& status) {
  return status.battery_percent ? std::to_string(*status.battery_percent) + "%" : "capacity not set";
}
}  // namespace

Bq27220Power::Bq27220Power()
    : chip_(
          // Probed first: a transfer to a gauge without a cell logs an error each time.
          [this]() -> std::optional<bool> {
            const esp_err_t err = i2c_master_probe(bus_, hg::Bq27220::kI2cAddress, 50);
            if (err == ESP_OK) return true;
            if (err == ESP_ERR_NOT_FOUND) return false;
            return std::nullopt;
          },
          [this](uint8_t command, uint16_t& value) {
            uint8_t raw[2];
            if (i2c_master_transmit_receive(dev_, &command, 1, raw, sizeof(raw), 50) != ESP_OK) return false;
            value = static_cast<uint16_t>(raw[0] | (raw[1] << 8));
            return true;
          }) {}

bool Bq27220Power::begin(i2c_master_bus_handle_t bus) {
  if (!bus) return false;
  i2c_device_config_t cfg = {};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = hg::Bq27220::kI2cAddress;
  cfg.scl_speed_hz = 400000;
  if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) return false;
  bus_ = bus;
  // Started even without a cell: one can be plugged in later.
  const auto status = chip_.read();
  if (!status) {
    ESP_LOGW("hg.power", "BQ27220 fuel gauge: read failed");
  } else if (status->battery_present == false) {
    ESP_LOGI("hg.power", "BQ27220 fuel gauge: no answer, no battery fitted");
  } else {
    ESP_LOGI("hg.power", "BQ27220 fuel gauge: %u mV, %s, %s", status->battery_mv.value_or(0),
             percent_text(*status).c_str(), status->charging == true ? "charging" : "not charging");
  }
  return true;
}

std::optional<hg::PowerStatus> Bq27220Power::read() {
  const auto status = chip_.read();
  if (!status || !status->battery_mv) return status;
  // Read every 5 s; logged when the current moves, else once a minute.
  constexpr int kStepMa = 50, kQuietReads = 12;
  const int ma = chip_.current_ma();
  if (std::abs(ma - logged_ma_) >= kStepMa || ++quiet_reads_ >= kQuietReads) {
    ESP_LOGI("hg.power", "battery %u mV, %d mA, %s", *status->battery_mv, ma, percent_text(*status).c_str());
    logged_ma_ = ma;
    quiet_reads_ = 0;
  }
  return status;
}

}  // namespace hgp
