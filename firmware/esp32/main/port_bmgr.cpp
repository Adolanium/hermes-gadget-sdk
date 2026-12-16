#include "port_bmgr.hpp"

#include <algorithm>
#include <cstring>

#include "dev_display_lcd.h"
#include "dev_lcd_touch.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_ops.h"

namespace hgp {
namespace {

constexpr const char* TAG = "hg.bmgr";
constexpr char kBoardTag[] = "HGBOARD=" CONFIG_HG_BOARD_NAME;
constexpr char kDisplay[] = "display_lcd";
constexpr char kTouch[] = "lcd_touch";
constexpr int kBandRows = 16;

esp_err_t co5300_brightness(esp_lcd_panel_handle_t panel, int level) {
  // ESP-IDF takes a 0–255 level. The CO5300 driver takes a percentage.
  const auto percent = (std::clamp(level, 0, 255) * 100 + 127) / 255;
  return esp_lcd_panel_co5300_set_brightness(panel, static_cast<uint8_t>(percent));
}

bool transfer_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* arg) {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(arg), &woken);
  if (woken) portYIELD_FROM_ISR();  // SPI panel IO ignores the callback return value
  return false;
}

}  // namespace

const char* board_tag() { return kBoardTag; }

void* bmgr_device(const char* name) {
  if (esp_board_manager_init_device_by_name(name) != ESP_OK) return nullptr;
  void* handle = nullptr;
  if (esp_board_manager_get_device_handle(name, &handle) == ESP_OK && handle) return handle;
  esp_board_manager_deinit_device_by_name(name);
  return nullptr;
}

i2c_master_bus_handle_t bmgr_i2c(const char* name) {
  void* handle = nullptr;
  return esp_board_manager_get_periph_handle(name, &handle) == ESP_OK
      ? static_cast<i2c_master_bus_handle_t>(handle) : nullptr;
}

bool BmgrDisplay::begin() {
  const auto* cfg = bmgr_config<dev_display_lcd_config_t>(kDisplay);
  if (!cfg || !cfg->sub_type || std::strcmp(cfg->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_SPI) != 0 ||
      !cfg->lcd_width || !cfg->lcd_height || cfg->lcd_height % 2 ||
      (cfg->frame_format != DEV_DISPLAY_LCD_FRAME_FORMAT_RGB565_LE &&
       cfg->frame_format != DEV_DISPLAY_LCD_FRAME_FORMAT_RGB565_BE)) {
    ESP_LOGE(TAG, "expected a SPI RGB565 display with an even height");
    return false;
  }
  const auto* lcd = static_cast<const dev_display_lcd_handles_t*>(bmgr_device(kDisplay));
  if (!lcd) return false;

  const size_t row_bytes = cfg->lcd_width * sizeof(uint16_t);
  pixels_ = static_cast<uint16_t*>(heap_caps_calloc(cfg->lcd_height, row_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  bounce_ = static_cast<uint16_t*>(heap_caps_malloc(row_bytes * kBandRows, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  done_ = xSemaphoreCreateBinary();
  esp_lcd_panel_io_callbacks_t callbacks{};
  callbacks.on_color_trans_done = &transfer_done;
  if (!lcd->panel_handle || !lcd->io_handle || !pixels_ || !bounce_ || !done_ ||
      esp_lcd_panel_io_register_event_callbacks(lcd->io_handle, &callbacks, done_) != ESP_OK) {
    ESP_LOGE(TAG, "could not set up the SPI display framebuffer and DMA");
    esp_board_manager_deinit_device_by_name(kDisplay);
    if (done_) vSemaphoreDelete(done_);
    free(bounce_);
    free(pixels_);
    return false;
  }
  panel_ = lcd->panel_handle;
  controller_ = cfg->chip ? cfg->chip : cfg->sub_type;
  // The managed CO5300 driver exposes brightness through its own API.
  if (!panel_->set_brightness && std::strcmp(controller_, "co5300") == 0)
    panel_->set_brightness = &co5300_brightness;
  info_.width = cfg->lcd_width;
  info_.height = cfg->lcd_height;
  info_.swap_bytes = cfg->frame_format == DEV_DISPLAY_LCD_FRAME_FORMAT_RGB565_BE;
  info_.has_backlight = panel_->set_brightness != nullptr;
  info_.corner_inset = CONFIG_HG_DISPLAY_CORNER_INSET;
  info_.font_scale = CONFIG_HG_DISPLAY_FONT_SCALE;
  info_.mascot_px = CONFIG_HG_DISPLAY_MASCOT_PX;
#if CONFIG_HG_DISPLAY_EMISSIVE
  info_.emissive = true;
#endif
  bands_.emplace(info_.height, kBandRows, 100,
      [this, row_bytes](int y, int rows) {
        std::memcpy(bounce_, pixels_ + static_cast<size_t>(y) * info_.width, row_bytes * rows);
        return esp_lcd_panel_draw_bitmap(panel_, 0, y, info_.width, y + rows, bounce_) == ESP_OK;
      },
      [this](uint32_t ms) { return xSemaphoreTake(done_, pdMS_TO_TICKS(ms)) == pdTRUE; });
  ESP_LOGI(TAG, "%s %ux%u ready", controller_, info_.width, info_.height);
  return true;
}

void BmgrDisplay::flush(uint16_t y0, uint16_t y1) {
  // CO5300 needs an even starting row and span.
  report_band_event(TAG, bands_->flush(y0 & ~1, std::min<int>(info_.height, (y1 + 1) & ~1)));
}

void BmgrDisplay::set_backlight(uint8_t percent) {
  if (!info_.has_backlight) return;
  const bool on = percent != 0;
  if (on && !panel_on_) {
    if (!esp_ok(esp_lcd_panel_disp_on_off(panel_, true), TAG, "display on")) return;
    panel_on_ = true;
  }
  esp_ok(esp_lcd_panel_set_brightness(panel_, 255u * std::min<int>(percent, 100) / 100u), TAG, "brightness");
  if (!on && panel_on_ && esp_ok(esp_lcd_panel_disp_on_off(panel_, false), TAG, "display off")) panel_on_ = false;
}

bool BmgrTouch::begin(const hg::DisplayInfo& display) {
  const auto* cfg = bmgr_config<dev_lcd_touch_config_t>(kTouch);
  if (!cfg || !cfg->sub_type || std::strcmp(cfg->sub_type, ESP_BOARD_DEVICE_LCD_TOUCH_SUB_TYPE_I2C) != 0)
    return false;
  const auto* device = static_cast<const dev_lcd_touch_handles_t*>(bmgr_device(kTouch));
  if (!device) return false;
  touch_ = device->touch_handle;
  if (!touch_) {
    esp_board_manager_deinit_device_by_name(kTouch);
    return false;
  }
  display_ = display;
  chip_ = cfg->chip;
  active_level_ = touch_->config.levels.interrupt;
  const auto pin = touch_->config.int_gpio_num;
  if (GPIO_IS_VALID_GPIO(pin) &&
      esp_lcd_touch_register_interrupt_callback_with_data(touch_, &on_int, this) == ESP_OK) {
    irq_ = pin;
  }
  TaskHandle_t task = nullptr;
  if (xTaskCreate([](void* arg) { static_cast<BmgrTouch*>(arg)->task(); },
                  "hg-touch", 4096, this, 4, &task) != pdPASS) {
    esp_board_manager_deinit_device_by_name(kTouch);
    touch_ = nullptr;
    return false;
  }
  task_ = task;
  return true;
}

void BmgrTouch::on_int(esp_lcd_touch_handle_t touch) {
  auto* self = static_cast<BmgrTouch*>(touch->config.user_data);
  ++self->int_edges_;
  self->irq_pending_ = true;
  BaseType_t woken = pdFALSE;
  if (const auto task = self->task_.load()) vTaskNotifyGiveFromISR(task, &woken);
  if (woken) portYIELD_FROM_ISR();
}

void BmgrTouch::task() {
  TouchSample last{};
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
    if (irq_ >= 0 && !irq_pending_.exchange(false) && !last.touching &&
        gpio_get_level(static_cast<gpio_num_t>(irq_)) != active_level_) continue;
    ++reads_;
    esp_lcd_touch_point_data_t point{};
    uint8_t count = 0;
    const bool good = esp_lcd_touch_read_data(touch_) == ESP_OK &&
                      esp_lcd_touch_get_data(touch_, &point, &count, 1) == ESP_OK;
    if (good) {
      consecutive_errors_ = 0;
    } else {
      ++errors_;
      if (++consecutive_errors_ < 5 || !last.touching) continue;
    }
    TouchSample next = last;
    next.touching = good && count != 0;
    if (next.touching) {
      next.x = std::min<int>(point.x, display_.width - 1);
      next.y = std::min<int>(point.y, display_.height - 1);
    }
    if ((next.touching || last.touching) && events::post(EventType::Touch, &next, sizeof(next))) {
      last = next;
      ++posted_;
    }
  }
}

hg::json::Value BmgrTouch::stats() const {
  return hg::json::Value::object().set("chip", chip_).set("reads", reads_.load())
      .set("read_errors", errors_.load()).set("error_streak", consecutive_errors_.load())
      .set("int_edges", int_edges_.load()).set("posted", posted_.load());
}

}  // namespace hgp
