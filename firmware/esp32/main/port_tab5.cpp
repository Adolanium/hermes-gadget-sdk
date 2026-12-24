// M5Stack Tab5: two PI4IOE5V6416 I/O expanders on the internal I2C bus.
//
// The sequence follows M5Stack's own BSP (M5Tab5-UserDemo,
// components/m5stack_tab5/m5stack_tab5.c, bsp_io_expander_pi4ioe_init):
//
//   0x43  P1 speaker amplifier enable   P2 EXT 5 V      P4 LCD reset
//         P5 touch reset                P6 camera reset P7 headphone detect (in)
//   0x44  P0 WLAN_PWR_EN (ESP32-C6)     P3 USB-A 5 V    P4 power-off pulse
//         P5 QC (low = on)              P6 IRQ (in)     P7 charge enable
//
// The LCD reset line has no 1.8 V pull-up on the panel side, so P4 must never
// drive 3.3 V: it is pulled low as an output, then released by turning it into
// an input with the internal pull-up. Do not "simplify" that into a push-pull
// high.
//
// This runs before Wi-Fi: the C6 is unpowered until 0x44 P0 goes high.
#include "port.hpp"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace hgp {
namespace {
constexpr const char* TAG = "hg.tab5";
constexpr uint8_t kIoe1 = 0x43, kIoe2 = 0x44;
constexpr uint8_t kReset = 0x01, kDir = 0x03, kOut = 0x05, kHighZ = 0x07, kInDefault = 0x09, kPullEn = 0x0B,
                  kPullSel = 0x0D, kIntMask = 0x11;
constexpr uint8_t kSpeakerBit = 1u << 1;
constexpr int kTimeoutMs = 50;

i2c_master_dev_handle_t g_ioe1 = nullptr;
i2c_master_dev_handle_t g_ioe2 = nullptr;

bool write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
  const uint8_t data[] = {reg, value};
  return i2c_master_transmit(dev, data, sizeof(data), kTimeoutMs) == ESP_OK;
}

bool read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t& value) {
  return i2c_master_transmit_receive(dev, &reg, 1, &value, 1, kTimeoutMs) == ESP_OK;
}

i2c_master_dev_handle_t add(i2c_master_bus_handle_t bus, uint8_t addr) {
  if (i2c_master_probe(bus, addr, kTimeoutMs) != ESP_OK) {
    ESP_LOGE(TAG, "no PI4IOE5V6416 at 0x%02x", addr);
    return nullptr;
  }
  i2c_device_config_t cfg = {};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = addr;
  cfg.scl_speed_hz = 400000;
  i2c_master_dev_handle_t dev = nullptr;
  if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return nullptr;
  return dev;
}

bool soft_reset(i2c_master_dev_handle_t dev) {
  uint8_t ignored = 0;
  return write(dev, kReset, 0xFF) && read(dev, kReset, ignored);  // the read clears the reset flag
}
}  // namespace

bool tab5_begin(i2c_master_bus_handle_t bus) {
  if (!bus) return false;
  if (g_ioe1 && g_ioe2) return true;
  g_ioe1 = add(bus, kIoe1);
  g_ioe2 = add(bus, kIoe2);
  if (!g_ioe1 || !g_ioe2) return false;

  // 0x43. Same values as M5Stack's BSP, except the speaker amplifier (P1)
  // starts off: CodecSpeaker switches it through tab5_set_amplifier().
  bool ok = soft_reset(g_ioe1) && write(g_ioe1, kPullSel, 0b01111111) && write(g_ioe1, kPullEn, 0b01111111) &&
            write(g_ioe1, kOut, static_cast<uint8_t>(0b01100110 & ~kSpeakerBit)) && write(g_ioe1, kHighZ, 0) &&
            write(g_ioe1, kDir, 0b01111111);  // P4 (LCD reset) driven low
  if (!ok) {
    ESP_LOGE(TAG, "expander 0x43 setup failed");
    return false;
  }
  vTaskDelay(pdMS_TO_TICKS(10));
  // Release the LCD reset: P4 becomes an input, held high by the pull-up.
  if (!write(g_ioe1, kDir, 0b01101111)) {
    ESP_LOGE(TAG, "LCD reset release failed");
    return false;
  }
  vTaskDelay(pdMS_TO_TICKS(50));

  // 0x44: Wi-Fi module power, USB-A 5 V on; charging left as M5Stack's BSP leaves it.
  ok = soft_reset(g_ioe2) && write(g_ioe2, kDir, 0b10111001) && write(g_ioe2, kHighZ, 0b00000110) &&
       write(g_ioe2, kPullSel, 0b10111001) && write(g_ioe2, kPullEn, 0b11111001) &&
       write(g_ioe2, kInDefault, 0b01000000) && write(g_ioe2, kIntMask, 0b10111111) &&
       write(g_ioe2, kOut, 0b00001001);
  if (!ok) {
    ESP_LOGE(TAG, "expander 0x44 setup failed");
    return false;
  }
  // Give the C6 time to boot before esp_hosted resets and probes it.
  vTaskDelay(pdMS_TO_TICKS(100));
  ESP_LOGI(TAG, "I/O expanders ready (C6 powered, LCD reset released)");
  return true;
}

void tab5_set_amplifier(bool on) {
  if (!g_ioe1) return;
  uint8_t out = 0;
  if (!read(g_ioe1, kOut, out)) return;
  const uint8_t next = on ? static_cast<uint8_t>(out | kSpeakerBit) : static_cast<uint8_t>(out & ~kSpeakerBit);
  if (next != out && !write(g_ioe1, kOut, next)) ESP_LOGW(TAG, "speaker amplifier switch failed");
}
}  // namespace hgp
