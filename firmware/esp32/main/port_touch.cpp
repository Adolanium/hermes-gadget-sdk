// Touch controllers, a key mirrored on a TCA9554 or PCF8574 expander and a
// rotary encoder, polled from their own task. Samples become Touch, Key and
// Encoder events; the app task turns them into gestures (hg::TouchGestures)
// and button presses.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <algorithm>
#include <utility>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "axs5106.hpp"
#include "cst816.hpp"
#include "touch_delivery.hpp"
#include "esp_lcd_touch_gt911.h"
#if SOC_MIPI_DSI_SUPPORTED
#include "esp_lcd_touch_st7123.h"
#endif
#include "esp_lcd_touch_tt21100.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch_spd2010.h"
#include "freertos/task.h"

namespace hgp {
namespace {

const char* TAG = "hg.touch";
constexpr uint32_t kPollMs = 20;
constexpr uint32_t kDozePollMs = 50;
// Dozing with INT armed as a wake source: the sleep exit hook and nudge() end the wait, so the
// task needs no poll of its own and the CPU stays in light sleep between Wi-Fi beacons.
constexpr uint32_t kArmedDozeWaitMs = 1000;
constexpr uint8_t kTca9554Input = 0x00;
constexpr uint8_t kCstAck = 0xAB;

// AXS5106L register reads on this board are a stopped write of the address,
// then a read. A repeated start is not how its examples collect the report.
bool axs5106_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* data, size_t len, int timeout_ms) {
  if (i2c_master_transmit(dev, &reg, 1, timeout_ms) != ESP_OK) return false;
  return i2c_master_receive(dev, data, len, timeout_ms) == ESP_OK;
}

}  // namespace

bool TouchInput::begin(const TouchConfig& touch, const ExpanderKeyConfig& key, const EncoderConfig& encoder,
                       i2c_master_bus_handle_t bus, i2c_master_bus_handle_t key_bus) {
  if (!bus) return false;
  touch_ = touch;
  key_ = key;
  if (touch.enabled && touch.controller == TouchController::Ft5x06) {
    esp_lcd_panel_io_i2c_config_t io_cfg = {};
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS;
    io_cfg.scl_speed_hz = 100000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.flags.disable_control_phase = 1;
    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_touch_config_t cfg = {};
    cfg.x_max = touch.width;
    cfg.y_max = touch.height;
    // CoreS3's expander has already released reset; the 2.06" watch wires it to a GPIO.
    cfg.rst_gpio_num = touch.rst >= 0 ? static_cast<gpio_num_t>(touch.rst) : GPIO_NUM_NC;
    cfg.int_gpio_num = GPIO_NUM_NC;
    if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) == ESP_OK &&
        esp_lcd_touch_new_i2c_ft5x06(io, &cfg, &managed_touch_) != ESP_OK) esp_lcd_panel_io_del(io);
    if (managed_touch_ && touch.int_gpio >= 0) gate_on_int();
  } else if (touch.enabled && touch.controller == TouchController::Gt911) {
    begin_gt911(bus);
#if CONFIG_HG_BOARD_M5STACK_TAB5  // only the Tab5 build links the ST7123 touch driver
  } else if (touch.enabled && touch.controller == TouchController::St7123) {
    // The ST7123/ST7121 panel's own touch (M5Stack Tab5). Its reset rides the
    // expander, already released; INT is not used, the driver is polled.
    // Same fields as ESP_LCD_TOUCH_IO_I2C_ST7123_CONFIG(), whose out-of-order
    // designated initializers don't compile as C++.
    esp_lcd_panel_io_i2c_config_t io_cfg = {};
    io_cfg.dev_addr = touch.addr;
    io_cfg.control_phase_bytes = 1;
    io_cfg.lcd_cmd_bits = 16;
    io_cfg.flags.disable_control_phase = 1;
    io_cfg.scl_speed_hz = 400000;
    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_touch_config_t cfg = {};
    cfg.x_max = touch.width;
    cfg.y_max = touch.height;
    cfg.rst_gpio_num = GPIO_NUM_NC;
    cfg.int_gpio_num = GPIO_NUM_NC;
    cfg.flags.swap_xy = touch.swap_xy;
    cfg.flags.mirror_x = touch.mirror_x;
    cfg.flags.mirror_y = touch.mirror_y;
    if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) == ESP_OK &&
        esp_lcd_touch_new_i2c_st7123(io, &cfg, &managed_touch_) != ESP_OK) esp_lcd_panel_io_del(io);
    if (managed_touch_) ESP_LOGI(TAG, "ST7123 touch ready at 0x%02x, %ux%u", touch.addr, touch.width, touch.height);
    else ESP_LOGE(TAG, "ST7123 touch at 0x%02x did not start", touch.addr);
#endif
  } else if (touch.enabled && touch.controller == TouchController::Box3) {
    begin_box_touch(bus);
  } else if (touch.enabled && touch.controller == TouchController::Spd2010) {
    esp_lcd_panel_io_i2c_config_t io_cfg = {};
    io_cfg.dev_addr = touch.addr;
    io_cfg.scl_speed_hz = 100000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.lcd_cmd_bits = 0;
    io_cfg.flags.disable_control_phase = 1;
    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_touch_config_t cfg = {};
    cfg.x_max = touch.width;
    cfg.y_max = touch.height;
    // The expander pulse already released reset. INT is gated below.
    cfg.rst_gpio_num = GPIO_NUM_NC;
    cfg.int_gpio_num = GPIO_NUM_NC;
    cfg.flags.swap_xy = touch.swap_xy;
    cfg.flags.mirror_x = touch.mirror_x;
    cfg.flags.mirror_y = touch.mirror_y;
    if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) == ESP_OK &&
        esp_lcd_touch_new_i2c_spd2010(io, &cfg, &managed_touch_) != ESP_OK) esp_lcd_panel_io_del(io);
    if (managed_touch_ && touch.int_gpio >= 0) gate_on_int();
  } else if (touch.enabled && touch.controller == TouchController::Axs5106) {
    // Poll register 0x01. Do not send the CST816 0xFE or CST9217 0xD1 command.
    if (touch.rst >= 0) {
      gpio_config_t rst = {};
      rst.pin_bit_mask = 1ULL << touch.rst;
      rst.mode = GPIO_MODE_OUTPUT;
      gpio_config(&rst);
      gpio_set_level(static_cast<gpio_num_t>(touch.rst), 0);
      vTaskDelay(pdMS_TO_TICKS(10));
      gpio_set_level(static_cast<gpio_num_t>(touch.rst), 1);
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (touch.int_gpio >= 0) {
      gpio_config_t irq = {};
      irq.pin_bit_mask = 1ULL << touch.int_gpio;
      irq.mode = GPIO_MODE_INPUT;
      irq.pull_up_en = GPIO_PULLUP_ENABLE;
      gpio_config(&irq);
    }
    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.device_address = touch.addr;
    dev.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(bus, &dev, &touch_dev_) == ESP_OK) {
      bool answered = false;
      uint8_t data[6] = {};
      for (int attempt = 0; attempt < 5 && !answered; ++attempt) {
        answered = axs5106_read(touch_dev_, 0x01, data, sizeof(data), 50);
        if (!answered) vTaskDelay(pdMS_TO_TICKS(10));
      }
      if (!answered) {
        ESP_LOGW(TAG, "AXS5106 at 0x%02x did not answer", touch.addr);
        i2c_master_bus_rm_device(touch_dev_);
        touch_dev_ = nullptr;
      } else {
        uint8_t id[3] = {};
        if (axs5106_read(touch_dev_, 0x08, id, sizeof(id), 50)) {
          ESP_LOGI(TAG, "AXS5106 id %02x %02x %02x", id[0], id[1], id[2]);
        }
      }
    }
  } else if (touch.enabled && touch.controller == TouchController::Cst226) {
    // Hynitron CST226SE shares reset with the display (already pulsed) and uses
    // 100 kHz I2C with 0xD000 7-byte reads + 0xD000AB frame clear.
    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.device_address = touch.addr;
    dev.scl_speed_hz = 100000;
    if (i2c_master_bus_add_device(bus, &dev, &touch_dev_) != ESP_OK) {
      ESP_LOGW(TAG, "CST226SE at 0x%02x could not be added", touch.addr);
      touch_dev_ = nullptr;
    }
  } else if (touch.enabled) {
    if (touch.rst >= 0) {
      gpio_config_t rst = {};
      rst.pin_bit_mask = 1ULL << touch.rst;
      rst.mode = GPIO_MODE_OUTPUT;
      gpio_config(&rst);
      gpio_set_level(static_cast<gpio_num_t>(touch.rst), 0);
      vTaskDelay(pdMS_TO_TICKS(10));
      gpio_set_level(static_cast<gpio_num_t>(touch.rst), 1);
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.device_address = touch.addr;
    dev.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(bus, &dev, &touch_dev_) == ESP_OK) {
      const uint8_t command_mode[2] = {touch.controller == TouchController::Cst816 ? uint8_t(0xFE) : uint8_t(0xD1), 0x01};
      if (i2c_master_transmit(touch_dev_, command_mode, sizeof(command_mode), 50) != ESP_OK) {
        ESP_LOGW(TAG, "touch controller at 0x%02x did not answer", touch.addr);
        if (touch.controller == TouchController::Cst816) {
          i2c_master_bus_rm_device(touch_dev_);
          touch_dev_ = nullptr;
        }
      }
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  if (key.enabled) {
    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.device_address = key.addr;
    dev.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(key_bus ? key_bus : bus, &dev, &key_dev_) != ESP_OK) key_dev_ = nullptr;
    if (key_dev_ && key.pcf8574) {
      // A PCF8574 pin reads as an input only while its output latch is high.
      const uint8_t release = 0xFF;
      if (i2c_master_transmit(key_dev_, &release, 1, 50) != ESP_OK) ESP_LOGW(TAG, "PCF8574 at 0x%02x did not answer", key.addr);
    }
  }
  if (encoder.a >= 0 && encoder.b >= 0) {
    encoder_pulse_per_detent_ = encoder.pulse_per_detent;
    encoder_steps_ = static_cast<int8_t>(encoder.steps_per_detent == 2 ? 2 : 4);
    gpio_config_t pins = {};
    pins.pin_bit_mask = (1ULL << encoder.a) | (1ULL << encoder.b);
    pins.mode = GPIO_MODE_INPUT;
    pins.pull_up_en = GPIO_PULLUP_ENABLE;
    pins.intr_type = GPIO_INTR_ANYEDGE;  // the ISR decoder needs the edges enabled
    if (gpio_config(&pins) == ESP_OK) {
      encoder_a_ = static_cast<gpio_num_t>(encoder.a);
      encoder_b_ = static_cast<gpio_num_t>(encoder.b);
      encoder_state_ = static_cast<uint8_t>((gpio_get_level(encoder_a_) << 1) | gpio_get_level(encoder_b_));
      // Edge-driven: polling loses most detents on fast turns (the quadrature
      // table needs every edge). Each edge steps the decoder in the ISR; the
      // task drains whole detents and posts them. The service may already be
      // installed by gate_on_int().
      const auto a_handler = encoder.pulse_per_detent ? &TouchInput::on_encoder_a_edge : &TouchInput::on_encoder_edge;
      const auto b_handler = encoder.pulse_per_detent ? &TouchInput::on_encoder_b_edge : &TouchInput::on_encoder_edge;
      const esp_err_t isr = gpio_install_isr_service(0);
      if (isr == ESP_OK || isr == ESP_ERR_INVALID_STATE) {
        gpio_isr_handler_add(encoder_a_, a_handler, this);
        gpio_isr_handler_add(encoder_b_, b_handler, this);
      } else {
        ESP_LOGW(TAG, "encoder ISR unavailable (%s); detents may drop on fast turns", esp_err_to_name(isr));
      }
    }
  }
  const bool has_encoder = encoder_a_ != GPIO_NUM_NC;
  if (!has_touch() && !key_dev_ && !has_encoder) return false;
  if (xTaskCreate(&TouchInput::task, "hg-touch", 3072, this, 5, nullptr) != pdPASS) {
    ESP_LOGE(TAG, "could not start the touch task");
    return false;
  }
  ESP_LOGI(TAG, "touch %s, key %s, encoder %s", has_touch() ? "ready" : "off", key_dev_ ? "ready" : "off",
           has_encoder ? "ready" : "off");
  return true;
}

bool TouchInput::read_touch(TouchSample& out) {
  if (managed_touch_) {
    if (esp_lcd_touch_read_data(managed_touch_) != ESP_OK) return false;
    uint16_t x = 0, y = 0;
    uint8_t points = 0;
    const bool down = esp_lcd_touch_get_coordinates(managed_touch_, &x, &y, nullptr, &points, 1);
    out = {down && points > 0, static_cast<int16_t>(x), static_cast<int16_t>(y)};
    return true;
  }
  if (touch_.controller == TouchController::Axs5106) {
    uint8_t data[14] = {};
    if (!axs5106_read(touch_dev_, 0x01, data, sizeof(data), 20)) return false;
    // The controller reports the glass's native axes. swap_xy is applied after
    // the mirror, matching the other touch drivers, so the limits here are the
    // pre-swap size.
    const int lim_w = touch_.swap_xy ? touch_.height : touch_.width;
    const int lim_h = touch_.swap_xy ? touch_.width : touch_.height;
    if (!hg::axs5106_touch(data, static_cast<uint16_t>(lim_w), static_cast<uint16_t>(lim_h), out.touching, out.x,
                           out.y)) {
      static int ignored = 0;
      if (ignored < 8) {
        ++ignored;
        ESP_LOGW(TAG, "AXS5106 point ignored %02x %02x %02x %02x %02x %02x", data[0], data[1], data[2], data[3], data[4], data[5]);
      }
      return false;
    }
    if (out.touching) {
      if (touch_.mirror_x && lim_w) out.x = static_cast<int16_t>(lim_w - 1 - out.x);
      if (touch_.mirror_y && lim_h) out.y = static_cast<int16_t>(lim_h - 1 - out.y);
      if (touch_.swap_xy) std::swap(out.x, out.y);
    }
    return true;
  }
  if (touch_.controller == TouchController::Cst816) {
    const uint8_t reg = 0x02;
    uint8_t data[5] = {};
    if (i2c_master_transmit_receive(touch_dev_, &reg, 1, data, sizeof(data), 20) != ESP_OK) return false;
    if (!hg::cst816_touch(data, touch_.width, touch_.height, out.touching, out.x, out.y)) return false;
    // Native panel coordinates. A board that rotates the glass sets these so
    // the touch lands on the pixel that was drawn there.
    if (out.touching) {
      if (touch_.mirror_x && touch_.width) out.x = static_cast<int16_t>(touch_.width - 1 - out.x);
      if (touch_.mirror_y && touch_.height) out.y = static_cast<int16_t>(touch_.height - 1 - out.y);
    }
    return true;
  }
  if (touch_.controller == TouchController::Cst226) {
    static const uint8_t reg_read[2] = {0xD0, 0x00};
    static const uint8_t reg_clear[3] = {0xD0, 0x00, kCstAck};
    uint8_t buf[7] = {};
    if (i2c_master_transmit_receive(touch_dev_, reg_read, sizeof(reg_read), buf, sizeof(buf), 20) != ESP_OK) return false;
    if (buf[6] != kCstAck) return false;
    (void)i2c_master_transmit(touch_dev_, reg_clear, sizeof(reg_clear), 20);
    const uint8_t points = buf[5] & 0x7F;
    const bool down = (buf[0] != kCstAck) && ((buf[0] & 0x0F) == 0x06) && (points > 0) && (buf[5] != 0x80);
    int x = (buf[1] << 4) | ((buf[3] >> 4) & 0x0F);
    int y = (buf[2] << 4) | (buf[3] & 0x0F);
    if (touch_.width && x >= touch_.width) x = touch_.width - 1;
    if (touch_.height && y >= touch_.height) y = touch_.height - 1;
    if (touch_.mirror_x && touch_.width) x = touch_.width - 1 - x;
    if (touch_.mirror_y && touch_.height) y = touch_.height - 1 - y;
    if (touch_.swap_xy) std::swap(x, y);
    out = {down, static_cast<int16_t>(x), static_cast<int16_t>(y)};
    return true;
  }
  const uint8_t reg[2] = {0xD0, 0x00};
  if (i2c_master_transmit(touch_dev_, reg, sizeof(reg), 20) != ESP_OK) return false;
  // The controller needs ~2 ms before the read; at least one tick whatever the tick rate.
  vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(2)));
  uint8_t buf[10] = {};
  if (i2c_master_receive(touch_dev_, buf, sizeof(buf), 20) != ESP_OK) return false;
  if (buf[6] != kCstAck) return false;  // not a valid report
  const int points = buf[5] & 0x7F;
  const bool down = points > 0 && (buf[0] & 0x0F) == 0x06;
  int x = (buf[1] << 4) | (buf[3] >> 4);
  int y = (buf[2] << 4) | (buf[3] & 0x0F);
  if (touch_.mirror_x && touch_.width) x = touch_.width - 1 - x;
  if (touch_.mirror_y && touch_.height) y = touch_.height - 1 - y;
  if (touch_.swap_xy) std::swap(x, y);
  out = {down, static_cast<int16_t>(x), static_cast<int16_t>(y)};
  return true;
}

bool TouchInput::begin_gt911(i2c_master_bus_handle_t bus) {
  if (touch_.rst >= 0) {
    gpio_config_t rst = {};
    rst.pin_bit_mask = 1ULL << touch_.rst;
    rst.mode = GPIO_MODE_OUTPUT;
    rst.pull_up_en = GPIO_PULLUP_ENABLE;
    if (gpio_config(&rst) != ESP_OK) {
      ESP_LOGE(TAG, "GT911 reset GPIO%d could not be configured", touch_.rst);
      return false;
    }
    gpio_set_level(static_cast<gpio_num_t>(touch_.rst), 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(static_cast<gpio_num_t>(touch_.rst), 1);
    vTaskDelay(pdMS_TO_TICKS(60));
  }
  if (touch_.int_gpio >= 0) {
    gpio_config_t int_line = {};
    int_line.pin_bit_mask = 1ULL << touch_.int_gpio;
    int_line.mode = GPIO_MODE_INPUT;
    int_line.pull_up_en = GPIO_PULLUP_DISABLE;
    int_line.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config(&int_line);
  }
  const bool at_5d = i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, 50) == ESP_OK;
  const bool at_14 = i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP, 50) == ESP_OK;
  if (!at_5d && !at_14) {
    ESP_LOGE(TAG, "no GT911 answered at 0x5D or 0x14 on the touch I2C bus");
    return false;
  }
  const uint8_t addr = at_14 ? ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP : ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
  esp_lcd_panel_io_i2c_config_t io_cfg = {};
  io_cfg.dev_addr = addr;
  io_cfg.scl_speed_hz = 400000;
  io_cfg.control_phase_bytes = 1;
  io_cfg.lcd_cmd_bits = 16;
  io_cfg.flags.disable_control_phase = 1;
  esp_lcd_panel_io_handle_t io = nullptr;
  if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) != ESP_OK) return false;
  esp_lcd_touch_config_t cfg = {};
  cfg.x_max = touch_.width;
  cfg.y_max = touch_.height;
  cfg.rst_gpio_num = GPIO_NUM_NC;
  cfg.int_gpio_num = GPIO_NUM_NC;
  cfg.flags.swap_xy = touch_.swap_xy;
  cfg.flags.mirror_x = touch_.mirror_x;
  cfg.flags.mirror_y = touch_.mirror_y;
  if (esp_lcd_touch_new_i2c_gt911(io, &cfg, &managed_touch_) != ESP_OK) {
    esp_lcd_panel_io_del(io);
    return false;
  }
  ESP_LOGI(TAG, "GT911 ready at 0x%02x, %ux%u", addr, touch_.width, touch_.height);
  return true;
}

bool TouchInput::begin_box_touch(i2c_master_bus_handle_t bus) {
  esp_lcd_panel_io_i2c_config_t io_cfg = {};
  io_cfg.scl_speed_hz = 100000;
  io_cfg.control_phase_bytes = 1;
  io_cfg.lcd_cmd_bits = 16;
  io_cfg.flags.disable_control_phase = 1;
  bool tt21100 = false;
  if (i2c_master_probe(bus, 0x5d, 50) == ESP_OK || i2c_master_probe(bus, 0x14, 50) == ESP_OK) {
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
    if (i2c_master_probe(bus, 0x5d, 50) != ESP_OK) io_cfg.dev_addr = 0x14;
  } else if (i2c_master_probe(bus, 0x24, 50) == ESP_OK) {
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_TT21100_ADDRESS;
    tt21100 = true;
  } else {
    return false;
  }
  esp_lcd_panel_io_handle_t io = nullptr;
  if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) != ESP_OK) return false;
  esp_lcd_touch_config_t cfg = {};
  cfg.x_max = touch_.width;
  cfg.y_max = touch_.height;
  cfg.rst_gpio_num = GPIO_NUM_NC;  // Display initialization already reset the shared line.
  cfg.int_gpio_num = touch_.int_gpio >= 0 ? static_cast<gpio_num_t>(touch_.int_gpio) : GPIO_NUM_NC;
  // TT21100 on BOX and BOX-3 mirrors X even when the board leaves the flag
  // clear. A board that sets mirror_x (Korvo-2) applies it to GT911 as well.
  cfg.flags.swap_xy = touch_.swap_xy;
  cfg.flags.mirror_x = tt21100 || touch_.mirror_x;
  cfg.flags.mirror_y = touch_.mirror_y;
  const esp_err_t err = tt21100 ? esp_lcd_touch_new_i2c_tt21100(io, &cfg, &managed_touch_)
                              : esp_lcd_touch_new_i2c_gt911(io, &cfg, &managed_touch_);
  if (err != ESP_OK) { esp_lcd_panel_io_del(io); return false; }
  return true;
}

bool TouchInput::read_port(uint8_t& value) {
  uint8_t reg = kTca9554Input;
  const esp_err_t err = key_.pcf8574 ? i2c_master_receive(key_dev_, &value, 1, 20)
                                     : i2c_master_transmit_receive(key_dev_, &reg, 1, &value, 1, 20);
  return err == ESP_OK;
}

bool TouchInput::key_level(uint8_t port) const {
  const bool high = (port >> key_.bit) & 1;
  return key_.active_high ? high : !high;
}

bool TouchInput::read_key(bool& pressed) {
  uint8_t value = 0;
  if (!read_port(value)) return false;
  pressed = key_level(value);
  return true;
}

// A quadrature step table: EncoderConfig::steps_per_detent steps (4 or 2) make one detent.
// Runs on every A/B edge: one quadrature step toward the next detent; the
// fourth step is a whole detent, parked for the task to post. Polling at the
// task's 20 ms cadence skipped edges on fast turns and dropped most detents.
void IRAM_ATTR TouchInput::on_encoder_edge(void* arg) {
  auto* self = static_cast<TouchInput*>(arg);
  static constexpr int8_t kStep[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
  const uint8_t state = static_cast<uint8_t>((gpio_get_level(self->encoder_a_) << 1) | gpio_get_level(self->encoder_b_));
  int8_t accum = static_cast<int8_t>(self->encoder_accumulator_ + kStep[(self->encoder_state_ << 2) | state]);
  self->encoder_state_ = state;
  self->encoder_edges_.fetch_add(1, std::memory_order_relaxed);
  BaseType_t woken = pdFALSE;
  if (accum >= self->encoder_steps_ || accum <= -self->encoder_steps_) {
    self->encoder_pending_ += accum > 0 ? 1 : -1;
    accum = 0;
    if (self->task_) vTaskNotifyGiveFromISR(static_cast<TaskHandle_t>(self->task_), &woken);
    if (woken) portYIELD_FROM_ISR();
  }
  self->encoder_accumulator_ = accum;
}

// Mouse-wheel style encoders (the Knob-1.8 ring): every detent emits a full low
// pulse on one channel and then, ~100-160 ms later, a full pulse on the other —
// the leading channel picks the direction (CW: A then B; CCW: B then A). A naive
// pulse-per-edge count cancels itself (each detent = +1 then -1), and a quadrature
// table sums to zero on the 11→01→11→10→11 walk, which is why both previous
// decoders never scrolled. So: the first assert edge arms the detent, the partner
// channel's assert edge completes it, and a 200 ms timeout posts solo pulses
// (fast spins blur the pairs together). Channel A leads = clockwise, B = counter-
// clockwise (mapping validated by the owner on hardware).
void TouchInput::encoder_pulse(int8_t channel) {
  auto* self = this;
  const gpio_num_t pin = channel > 0 ? self->encoder_a_ : self->encoder_b_;
  if (gpio_get_level(pin) != 0) return;  // only the assert edge
  const int64_t now = esp_timer_get_time();
  if (self->last_edge_us_ != INT64_MIN && now - self->last_edge_us_ < 20000) return;  // contact bounce
  self->last_edge_us_ = now;
  BaseType_t woken = pdFALSE;
  if (self->encoder_first_ == 0) {
    self->encoder_first_ = channel;  // leading edge: direction is decided here
    self->encoder_pair_deadline_us_ = now + 200000;
    return;                          // wait for the partner pulse or the task's timeout
  }
  if (channel != self->encoder_first_) {  // partner arrived: one full detent
    self->encoder_pending_ += self->encoder_first_ > 0 ? -1 : 1;  // A-led = CW
    self->encoder_first_ = 0;
    self->encoder_pair_deadline_us_ = 0;
    if (self->task_) vTaskNotifyGiveFromISR(static_cast<TaskHandle_t>(self->task_), &woken);
    if (woken) portYIELD_FROM_ISR();
  }
}

void IRAM_ATTR TouchInput::on_encoder_a_edge(void* arg) {
  static_cast<TouchInput*>(arg)->encoder_pulse(1);
}

void IRAM_ATTR TouchInput::on_encoder_b_edge(void* arg) {
  static_cast<TouchInput*>(arg)->encoder_pulse(-1);
}

// The 2.06's FT3168 dozes after idling: it then refuses most reads (every 20 ms poll failed for
// seconds at a time, each logging an error), and the touch that wakes it shows up only as one
// short INT pulse whose report is gone ~20 ms later (a polled task lost that tap). Its power
// registers (G_CTRL 0x86, the monitor delay 0x87) don't stay written. So, with INT wired, an
// interrupt on its falling edge wakes the task to read at once, and without a finger the chip is
// read only after an edge.
void TouchInput::gate_on_int() {
  gpio_config_t pin = {};
  pin.pin_bit_mask = 1ULL << touch_.int_gpio;
  pin.mode = GPIO_MODE_INPUT;
  pin.pull_up_en = GPIO_PULLUP_ENABLE;
  pin.intr_type = GPIO_INTR_NEGEDGE;
  if (gpio_config(&pin) != ESP_OK || !gpio_isr_service() ||
      gpio_isr_handler_add(static_cast<gpio_num_t>(touch_.int_gpio), &TouchInput::on_int, this) != ESP_OK) {
    ESP_LOGW(TAG, "touch INT on GPIO %d unavailable; polling the chip", touch_.int_gpio);
    return;
  }
  int_gated_ = true;
  ESP_LOGI(TAG, "touch read on INT (GPIO %d)", touch_.int_gpio);
  // SPD2010 holds INT low from reset until the first read sends the CPU-start
  // command. A falling-edge handler installed after that misses the level, the
  // task never reads, and the controller stays in BIOS. Sample once. The task
  // does not exist yet, so the flag is enough. An idle FT3168 sits high.
  if (gpio_get_level(static_cast<gpio_num_t>(touch_.int_gpio)) == 0) int_pending_ = true;
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
  if (touch_.int_wakes) {
    // The pin keeps its input and pull-up through light sleep, so a low INT can wake the chip.
    gpio_sleep_sel_dis(static_cast<gpio_num_t>(touch_.int_gpio));
    esp_pm_sleep_cbs_register_config_t cbs = {};
    cbs.exit_cb = &TouchInput::on_sleep_exit;
    cbs.exit_cb_user_arg = this;
    sleep_wake_ = esp_pm_light_sleep_register_cbs(&cbs) == ESP_OK;
    if (sleep_wake_) ESP_LOGI(TAG, "touch INT wakes light sleep");
  }
#endif
}

// While dozing, light sleep stops the edge ISR from running, and the FT3168's report is gone
// ~20 ms after its INT pulse. So INT becomes a low-level wake source instead (sharing the pin's
// interrupt type register, so the edge ISR is off meanwhile), and the sleep exit hook sends the
// task to read when INT is low after a wake. Awake again, the edge ISR comes back. With the
// touch_wake setting off, a doze leaves INT quiet: no wake, no read, only a key lights the screen.
// A touch_wake change during a doze (set_wakes nudges the task) re-arms with the new setting.
void TouchInput::arm_sleep_wake(bool dozing) {
  if (!sleep_wake_) return;
  if (dozing && sleep_wake_armed_ && quiet_ == wakes_.load()) arm_sleep_wake(false);
  if (dozing == sleep_wake_armed_) return;
  const auto pin = static_cast<gpio_num_t>(touch_.int_gpio);
  sleep_wake_armed_ = dozing;
  if (dozing) {
    quiet_ = !wakes_;
    gpio_intr_disable(pin);
    if (quiet_) return;
    gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    return;
  }
  if (!quiet_) gpio_wakeup_disable(pin);
  gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
  gpio_intr_enable(pin);
  if (gpio_get_level(pin) == 0) int_pending_ = true;  // a report may be waiting
}

esp_err_t IRAM_ATTR TouchInput::on_sleep_exit(int64_t, void* arg) {
  auto* self = static_cast<TouchInput*>(arg);
  if (!self->sleep_wake_armed_ || self->quiet_ || gpio_get_level(static_cast<gpio_num_t>(self->touch_.int_gpio)) != 0) return ESP_OK;
  self->int_pending_ = true;
  BaseType_t woken = pdFALSE;
  if (self->task_) vTaskNotifyGiveFromISR(static_cast<TaskHandle_t>(self->task_), &woken);
  return ESP_OK;
}

void IRAM_ATTR TouchInput::on_int(void* arg) {
  auto* self = static_cast<TouchInput*>(arg);
  self->int_pending_ = true;
  self->int_edges_.fetch_add(1, std::memory_order_relaxed);
  BaseType_t woken = pdFALSE;
  if (self->task_) vTaskNotifyGiveFromISR(static_cast<TaskHandle_t>(self->task_), &woken);
  if (woken) portYIELD_FROM_ISR();
}

// Without INT every poll reads; with it, only a pending report, a finger still
// down, or a line that is still low. SPD2010 leaves INT low until a read
// clears it. may_read consumes the pending flag before that read, so a failed
// status read would otherwise never be retried: the line never rises, and no
// second falling edge arrives. An idle FT3168 sits high and is not polled.
// A finger down is no reason to read an SPD2010: between reports it answers
// "no points", which reads as a lift and makes one tap two.
bool TouchInput::may_read(bool was_touching) {
  if (!int_gated_) return true;
  if (int_pending_.exchange(false)) return true;
  if (was_touching && touch_.controller != TouchController::Spd2010) return true;
  return gpio_get_level(static_cast<gpio_num_t>(touch_.int_gpio)) == 0;
}

void TouchInput::nudge() {
  if (task_) xTaskNotifyGive(static_cast<TaskHandle_t>(task_));
}

// Waits out the poll period, or less: an INT edge or an encoder detent ends
// the wait at once (both notify this task).
void TouchInput::wait(uint32_t ms) {
  ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
}

void TouchInput::task(void* arg) {
  auto* self = static_cast<TouchInput*>(arg);
  self->task_ = xTaskGetCurrentTaskHandle();
  bool was_touching = false, key_down = false;
  // A key already down at the first successful read is the press that powered the board
  // on (the SenseCAP Watcher's wheel), not CANCEL: ignore it until it is let go. A failed
  // first read leaves the baseline to the next one that succeeds.
  bool held_from_boot = false, key_baseline = false;
  if (self->key_dev_ && self->read_key(key_down)) {
    held_from_boot = key_down;
    key_baseline = true;
  }
  hg::Cst816Fault fault;
  TouchSample last{};
  // These two hand their samples to `delivery`, which posts a refused lift before a later touch.
  const bool cst226 = self->touch_.controller == TouchController::Cst226;
  const bool queued = cst226 || self->touch_.controller == TouchController::Spd2010;
  hg::TouchDelivery<TouchSample> delivery;
  // Touch INT on the key's expander (TouchConfig::int_expander_bit): one read of its input
  // port serves both. The first second is read regardless, so a controller still in its boot
  // state (its INT not yet meaningful) gets the reads that start it.
  const bool expander_int = self->key_dev_ && self->touch_.int_expander_bit >= 0;
  const int64_t ungated_until_us = esp_timer_get_time() + 1000000;
  for (;;) {
    self->last_loop_us_.store(esp_timer_get_time(), std::memory_order_relaxed);
    uint8_t port = 0;
    const bool port_ok = self->key_dev_ && self->read_port(port);
    bool touch_due = false;
    if (expander_int) {
      // Between reports the SPD2010 answers "no points", which would read as a lift, so a
      // finger held down stays down until INT says the controller has something new.
      const bool int_low = port_ok && !((port >> self->touch_.int_expander_bit) & 1);
      self->int_low_.store(int_low, std::memory_order_relaxed);
      // The ungated first second must not read during a touch either, or a held finger lifts.
      touch_due = int_low || (!was_touching && esp_timer_get_time() < ungated_until_us);
    } else {
      touch_due = self->may_read(was_touching);
    }
    TouchSample s{};
    bool read = false, ok = false;
    if (self->has_touch() && touch_due) {
      read = true;
      ok = self->read_touch(s);
      self->reads_.fetch_add(1, std::memory_order_relaxed);
      if (ok) {
        self->error_streak_.store(0, std::memory_order_relaxed);
        self->last_read_us_.store(esp_timer_get_time(), std::memory_order_relaxed);
      } else {
        self->read_errors_.fetch_add(1, std::memory_order_relaxed);
        self->error_streak_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    if (cst226 && read && !ok) delivery.read_failed();
    if (read && ok) {
      // Glass rows above the UI inset still belong to the top bar, not off-screen.
      s.y = static_cast<int16_t>(std::max(0, s.y - self->touch_.offset_y));
      fault.valid();
      if (queued) {
        was_touching = s.touching;
        delivery.offer(s);
      } else if (s.touching || was_touching) {
        // Every sample while the finger is down (gestures need the motion), plus the lift.
        const bool posted = events::post(EventType::Touch, &s, sizeof(s));
        (posted ? self->posted_ : self->post_drops_).fetch_add(1, std::memory_order_relaxed);
        // Raw polling controllers: keep the delivered state until enqueue succeeds, including a lift.
        const bool raw = self->touch_.controller == TouchController::Cst816 ||
                         self->touch_.controller == TouchController::Axs5106;
        if (posted || !raw) was_touching = s.touching;
      }
      last = s;
    } else if ((self->touch_.controller == TouchController::Cst816 ||
                self->touch_.controller == TouchController::Axs5106 ||
                self->touch_.controller == TouchController::Cst226) &&
               fault.release_due(was_touching)) {
      // Five failed polls (~100–200 ms plus scheduler delay): release once.
      // Retry if the event queue is full; do not silently lose the release.
      last.touching = false;
      if (cst226) delivery.offer(last);
      if (cst226 || events::post(EventType::Touch, &last, sizeof(last))) {
        was_touching = false;
        ESP_LOGW(TAG, "%s fault: held touch released after five failed polls",
                 self->touch_.controller == TouchController::Axs5106   ? "AXS5106"
                 : self->touch_.controller == TouchController::Cst226 ? "CST226"
                                                                       : "CST816");
      }
    }
    if (queued) {
      delivery.flush([self](const TouchSample& t) {
        const bool posted = events::post(EventType::Touch, &t, sizeof(t));
        (posted ? self->posted_ : self->post_drops_).fetch_add(1, std::memory_order_relaxed);
        return posted;
      });
    }
    const bool pressed = port_ok && self->key_level(port);
    if (port_ok && !key_baseline) {
      key_baseline = true;
      key_down = held_from_boot = pressed;
    } else if (port_ok && pressed != key_down) {
      key_down = pressed;
      if (held_from_boot) {
        held_from_boot = false;  // the power-on hold ended; the next press is a real one
      } else {
        KeySample k{pressed};
        events::post(EventType::Key, &k, sizeof(k));
      }
    }
    // Encoder detents arrive from the ISR (one per quadrature cycle); post each.
    int8_t pending = self->encoder_pending_.exchange(0);
    while (pending != 0) {
      const int8_t step = pending > 0 ? 1 : -1;
      pending = static_cast<int8_t>(pending - step);
      EncoderSample e{step};
      events::post(EventType::Encoder, &e, sizeof(e));
      self->encoder_detents_.fetch_add(1, std::memory_order_relaxed);
    }
    // Solo-pulse timeout: a detent whose partner never showed (fast spin or
    // a stop mid-pair) posts from its leading channel once 200 ms pass quiet.
    if (self->encoder_first_ != 0 && self->encoder_pair_deadline_us_ != 0 &&
        esp_timer_get_time() > self->encoder_pair_deadline_us_) {
      self->encoder_pending_ += self->encoder_first_ > 0 ? -1 : 1;  // A-led = CW
      self->encoder_first_ = 0;
      self->encoder_pair_deadline_us_ = 0;
    }
    // Dozing (screen off, on battery), poll less often so the chip can light-sleep
    // between polls; a touch still wakes the screen within about 50 ms. With INT armed
    // as a wake source and nothing else to poll, only a wake or nudge() ends the wait.
    // While a Wi-Fi join attempt holds the chip awake, the doze has no light sleep to wake
    // from, so INT stays on its edge interrupt and a tap is read as when awake.
    const bool dozing = EspSystem::dozing_now();
    self->arm_sleep_wake(dozing && !EspSystem::sleep_held_now());
    const bool int_only = self->sleep_wake_armed_ && !self->key_dev_ && self->encoder_a_ == GPIO_NUM_NC;
    self->wait(!dozing ? kPollMs : int_only ? kArmedDozeWaitMs : kDozePollMs);
  }
}

hg::json::Value TouchInput::stats() const {
  static const char* const kControllers[] = {"cst9217", "box3", "ft5x06", "cst816", "gt911", "spd2010", "axs5106", "st7123", "cst226"};
  const int64_t now = esp_timer_get_time();
  const auto ago_ms = [now](int64_t at) { return at ? static_cast<long long>((now - at) / 1000) : -1LL; };
  hg::json::Value t = hg::json::Value::object();
  if (has_touch()) {
    t.set("controller", kControllers[static_cast<int>(touch_.controller)])
        .set("read_on", touch_.int_expander_bit >= 0 && key_dev_ ? "expander_int" : int_gated_ ? "int" : "poll")
        .set("reads", static_cast<unsigned>(reads_.load(std::memory_order_relaxed)))
        .set("read_errors", static_cast<unsigned>(read_errors_.load(std::memory_order_relaxed)))
        .set("error_streak", static_cast<unsigned>(error_streak_.load(std::memory_order_relaxed)))
        .set("last_read_ms_ago", ago_ms(last_read_us_.load(std::memory_order_relaxed)))
        .set("events", static_cast<unsigned>(posted_.load(std::memory_order_relaxed)))
        .set("events_dropped", static_cast<unsigned>(post_drops_.load(std::memory_order_relaxed)));
    if (int_gated_) {
      t.set("int_edges", static_cast<unsigned>(int_edges_.load(std::memory_order_relaxed)))
          .set("int_low", gpio_get_level(static_cast<gpio_num_t>(touch_.int_gpio)) == 0);
    }
  }
  if (touch_.int_expander_bit >= 0 && key_dev_) t.set("int_low", int_low_.load(std::memory_order_relaxed));
  if (encoder_a_ != GPIO_NUM_NC) {
    t.set("encoder", hg::json::Value::object()
                         .set("edges", static_cast<unsigned>(encoder_edges_.load(std::memory_order_relaxed)))
                         .set("detents", static_cast<unsigned>(encoder_detents_.load(std::memory_order_relaxed)))
                         .set("a", gpio_get_level(encoder_a_))
                         .set("b", gpio_get_level(encoder_b_)));
  }
  // The task loops at least once a second, even dozing: a larger number means it is stuck.
  t.set("task_ms_ago", ago_ms(last_loop_us_.load(std::memory_order_relaxed)));
  return t;
}

}  // namespace hgp
