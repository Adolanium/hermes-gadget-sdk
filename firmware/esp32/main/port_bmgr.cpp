#include "port_bmgr.hpp"

#include <algorithm>
#include <cstring>
#include <numeric>
#include <string_view>

#include "port_bmgr_custom.hpp"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_ops.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "dev_display_lcd.h"
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_SPI_SUPPORT
#include "periph_spi.h"
#endif
#if CONFIG_ESP_BOARD_DEV_LEDC_CTRL_SUPPORT
#include "dev_ledc_ctrl.h"
#endif
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
#include "dev_gpio_ctrl.h"
#endif
#if CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT
#include "dev_button.h"
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
#include "dev_audio_codec.h"
#endif
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
#include "dev_lcd_touch.h"
#endif

namespace hgp {
namespace {

constexpr const char* TAG = "hg.bmgr";
constexpr char kDisplay[] = "display_lcd";
constexpr char kTouch[] = "lcd_touch";
constexpr uint32_t kTransferTimeoutMs = 120;

void release_device(const char* name) {
  esp_board_manager_deinit_device_by_name(name);
}

bool transfer_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* ctx) {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(ctx), &woken);
  if (woken) portYIELD_FROM_ISR();
  return false;
}

#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT
bool dpi_done(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void* ctx) {
  if (!xPortInIsrContext()) {
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(ctx));
    return false;
  }
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(ctx), &woken);
  return woken != pdFALSE;
}
#endif

void keep_pin(int pin) {
  if (GPIO_IS_VALID_GPIO(pin)) gpio_sleep_sel_dis(static_cast<gpio_num_t>(pin));
}

bool is_rgb(std::string_view sub_type) {
  return sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB || sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB_3WIRE_SPI;
}

#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
const dev_lcd_touch_i2c_sub_config_t* touch_i2c(const dev_lcd_touch_config_t* cfg) {
  if (!cfg || !cfg->sub_type || std::strcmp(cfg->sub_type, ESP_BOARD_DEVICE_LCD_TOUCH_SUB_TYPE_I2C) != 0)
    return nullptr;
  return &cfg->sub_cfg.i2c;
}
#endif

}  // namespace

bool bmgr_has_device(const char* name, const char* type) {
  void* cursor = nullptr;
  const char* candidate = nullptr;
  while (esp_board_device_iterate_name_by_type(type, &cursor, &candidate) == ESP_OK) {
    if (std::strcmp(candidate, name) == 0) return true;
  }
  return false;
}

void* bmgr_device(const char* name) {
  if (esp_board_manager_init_device_by_name(name) != ESP_OK) return nullptr;
  void* value = nullptr;
  if (esp_board_manager_get_device_handle(name, &value) == ESP_OK && value) return value;
  release_device(name);
  return nullptr;
}

i2c_master_bus_handle_t bmgr_i2c(const char* name) {
  return bmgr_periph<i2c_master_bus_t>(name);
}

void BmgrDisplay::reserve_framebuffer() {
  const auto* cfg = bmgr_config<dev_display_lcd_config_t>(kDisplay);
  if (!cfg || !cfg->sub_type || !cfg->lcd_width || !cfg->lcd_height) return;
  const bool swap = cfg->swap_xy && is_rgb(cfg->sub_type);
  const int width = swap ? cfg->lcd_height : cfg->lcd_width;
  const int height = swap ? cfg->lcd_width : cfg->lcd_height;
  frame_rows_ = CONFIG_HG_DISPLAY_FRAME_ROWS > 0 ? std::min(CONFIG_HG_DISPLAY_FRAME_ROWS, height) : height;
  if (CONFIG_HG_DISPLAY_FRAME_ROWS == 0 && heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) return;
  // A single contiguous internal block is much easier to obtain before the
  // Wi-Fi driver, event queue, and audio stacks start allocating.
  pixels_ = static_cast<uint16_t*>(heap_caps_calloc(
      static_cast<size_t>(width) * frame_rows_, sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

bool BmgrDisplay::begin() {
  const auto fail = [this](bool opened) {
    // A timed-out panel transfer can still own the bounce buffer and callback.
    if (!opened || esp_board_manager_deinit_device_by_name(kDisplay) == ESP_OK) {
      if (done_) vSemaphoreDelete(done_);
      done_ = nullptr;
      free(bounce_);
      bounce_ = nullptr;
    }
    free(pixels_);
    pixels_ = nullptr;
    panel_ = nullptr;
    return false;
  };
  const auto* cfg = bmgr_config<dev_display_lcd_config_t>(kDisplay);
  if (!cfg || !cfg->sub_type || !cfg->lcd_width || !cfg->lcd_height) return fail(false);
  if (cfg->frame_format != DEV_DISPLAY_LCD_FRAME_FORMAT_RGB565_LE &&
      cfg->frame_format != DEV_DISPLAY_LCD_FRAME_FORMAT_RGB565_BE) {
    ESP_LOGE(TAG, "unsupported framebuffer format %d for %s", cfg->frame_format, cfg->sub_type);
    return fail(false);
  }
  const auto sub_type = std::string_view(cfg->sub_type);
  const bool dsi = sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_DSI;
  const bool rgb = is_rgb(sub_type);
  const bool spi = sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_SPI;
  const bool i80 = sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_I80;
  if (!dsi && !rgb && !spi && !i80) return fail(false);

  const auto* lcd = static_cast<const dev_display_lcd_handles_t*>(bmgr_device(kDisplay));
  if (!lcd || !lcd->panel_handle) return fail(lcd != nullptr);
  panel_ = lcd->panel_handle;
  info_.width = cfg->lcd_width;
  info_.height = cfg->lcd_height;
  // The RGB factory's timings are in physical scanout coordinates.
  if (rgb && cfg->swap_xy) std::swap(info_.width, info_.height);
  info_.swap_bytes = cfg->frame_format == DEV_DISPLAY_LCD_FRAME_FORMAT_RGB565_BE;
#if CONFIG_HG_DISPLAY_ROUND
  info_.round = true;
#endif
  info_.corner_inset = CONFIG_HG_DISPLAY_CORNER_INSET;
  info_.font_scale = CONFIG_HG_DISPLAY_FONT_SCALE;
  info_.mascot_px = CONFIG_HG_DISPLAY_MASCOT_PX;
#if CONFIG_HG_DISPLAY_EMISSIVE
  info_.emissive = true;
#endif
#if CONFIG_HG_DISPLAY_MIRROR_SW_180
  mirror_180_ = dsi;
#endif
  flush_row_alignment_ = CONFIG_HG_DISPLAY_ALIGN_Y;
  if (!pixels_) {
    frame_rows_ = CONFIG_HG_DISPLAY_FRAME_ROWS > 0 ? std::min<int>(CONFIG_HG_DISPLAY_FRAME_ROWS, info_.height)
                                                  : info_.height;
    const size_t count = static_cast<size_t>(info_.width) * frame_rows_;
    pixels_ = static_cast<uint16_t*>(heap_caps_calloc(count, sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pixels_) pixels_ = static_cast<uint16_t*>(heap_caps_calloc(count, sizeof(uint16_t), MALLOC_CAP_8BIT));
  }
  bool ready = pixels_ && info_.width % CONFIG_HG_DISPLAY_ALIGN_X == 0;
  if (ready && spi) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_SPI_SUPPORT
    void* handle = nullptr;
    size_t max_bytes = 0;
    ready = esp_board_manager_get_periph_handle(cfg->sub_cfg.spi.spi_name, &handle) == ESP_OK && handle &&
            spi_bus_get_max_transaction_len(static_cast<periph_spi_handle_t*>(handle)->spi_port, &max_bytes) == ESP_OK;
    if (ready) ready = begin_panel_io(lcd->io_handle, max_bytes, false);
#endif
  } else if (ready && i80) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_I80_SUPPORT
    const auto& bus = cfg->sub_cfg.i80.bus_config;
#if CONFIG_GDMA_ENABLE_WEIGHTED_ARBITRATION
    const size_t burst = bus.dma_burst_size ? bus.dma_burst_size : 32;
    flush_row_alignment_ = std::lcm(flush_row_alignment_, burst / std::gcd(burst, info_.width * sizeof(uint16_t)));
#endif
    ready = begin_panel_io(lcd->io_handle, bus.max_transfer_bytes, true);
#endif
  } else if (ready && dsi) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT
    ready = begin_dsi(cfg->sub_cfg.dsi.use_dma2d);
#endif
  } else if (ready && rgb) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT
    if (sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB)
      rgb_refresh_on_demand_ = cfg->sub_cfg.rgb.panel_config.flags.refresh_on_demand;
#endif
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_3WIRE_SPI_SUPPORT
    if (sub_type == ESP_BOARD_DEVICE_LCD_SUB_TYPE_RGB_3WIRE_SPI)
      rgb_refresh_on_demand_ = cfg->sub_cfg.rgb_3wire_spi.rgb_panel_config.flags.refresh_on_demand;
#endif
  }

  if (!ready) {
    ESP_LOGE(TAG, "could not start %ux%u %s display", info_.width, info_.height, cfg->sub_type);
    return fail(true);
  }
  controller_ = cfg->chip ? cfg->chip : cfg->sub_type;
  find_backlight();
  set_backlight(CONFIG_HG_BACKLIGHT_DEFAULT);
  info_.has_backlight = static_cast<bool>(backlight_);
  ESP_LOGI(TAG, "display %s/%s %ux%u, framebuffer %d rows, backlight %s", controller_, cfg->sub_type,
           info_.width, info_.height, frame_rows_, info_.has_backlight ? "ready" : "absent");
  return true;
}

bool BmgrDisplay::begin_panel_io(esp_lcd_panel_io_handle_t io, size_t max_bytes, bool i80) {
  if (!io) return false;
  const size_t row_bytes = info_.width * sizeof(uint16_t);
  const size_t limit = esp_ptr_external_ram(pixels_) ? 20 : 4;
  size_t rows = std::min(limit, max_bytes / row_bytes);
  rows -= rows % flush_row_alignment_;
  if (!rows || info_.height % flush_row_alignment_ || frame_rows_ % flush_row_alignment_) return false;

  if (i80) {
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_I80_SUPPORT
    bounce_ = static_cast<uint16_t*>(esp_lcd_i80_alloc_draw_buffer(io, rows * row_bytes,
                                                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
#endif
  } else {
    bounce_ = static_cast<uint16_t*>(heap_caps_malloc(rows * row_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  }
  done_ = xSemaphoreCreateBinary();
  if (!bounce_ || !done_) return false;
  esp_lcd_panel_io_callbacks_t callbacks{};
  callbacks.on_color_trans_done = &transfer_done;
  if (esp_lcd_panel_io_register_event_callbacks(io, &callbacks, done_) != ESP_OK) return false;

  panel_flush_.emplace(frame_rows_, rows, kTransferTimeoutMs,
      [this, row_bytes](int y, int count) {
        std::memcpy(bounce_, pixels_ + static_cast<size_t>(y) * info_.width, count * row_bytes);
        const int top = frame_origin_ + y;
        return esp_lcd_panel_draw_bitmap(panel_, 0, top, info_.width, top + count, bounce_) == ESP_OK;
      },
      [this](uint32_t ms) { return xSemaphoreTake(done_, pdMS_TO_TICKS(ms)) == pdTRUE; });
  return true;
}

#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT
bool BmgrDisplay::begin_dsi(bool dma2d) {
  if (!dma2d && !mirror_180_) return true;
  // Keep DMA2D's copy source separate from the UI. BandFlush waits for
  // completion, and also protects that source if a completion arrives late.
  constexpr int kRows = 32;
  bounce_ = static_cast<uint16_t*>(heap_caps_malloc(
      static_cast<size_t>(info_.width) * kRows * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!bounce_) return false;
  if (dma2d) {
    done_ = xSemaphoreCreateBinary();
    esp_lcd_dpi_panel_event_callbacks_t callbacks{};
    callbacks.on_color_trans_done = &dpi_done;
    if (!done_ || esp_lcd_dpi_panel_register_event_callbacks(panel_, &callbacks, done_) != ESP_OK) {
      if (esp_lcd_dpi_panel_disable_dma2d(panel_) != ESP_OK) return false;
      if (done_) vSemaphoreDelete(done_);
      done_ = nullptr;
    }
  }

  panel_flush_.emplace(frame_rows_, kRows, kTransferTimeoutMs,
      [this](int y, int rows) {
        int top = frame_origin_ + y;
        if (mirror_180_) {
          top = info_.height - top - rows;
          const auto* src = pixels_ + static_cast<size_t>(y) * info_.width;
          std::reverse_copy(src, src + static_cast<size_t>(rows) * info_.width, bounce_);
        } else {
          std::copy_n(pixels_ + static_cast<size_t>(y) * info_.width,
                      static_cast<size_t>(rows) * info_.width, bounce_);
        }
        return esp_lcd_panel_draw_bitmap(panel_, 0, top, info_.width, top + rows, bounce_) == ESP_OK;
      },
      [this](uint32_t ms) { return !done_ || xSemaphoreTake(done_, pdMS_TO_TICKS(ms)) == pdTRUE; });
  return true;
}
#endif

void BmgrDisplay::flush(uint16_t y0, uint16_t y1) {
  if (!pixels_ || y0 >= y1 || y1 > info_.height) return;
  const int alignment = flush_row_alignment_;
  const int top = y0 - y0 % alignment;
  const int bottom = std::min<int>(info_.height, (y1 + alignment - 1) / alignment * alignment);
  const int first = top - frame_origin_;
  const int end = bottom - frame_origin_;
  if (first < 0 || end > frame_rows_) return;
  if (panel_flush_) {
    const auto event = panel_flush_->flush(first, end);
    if (framebuffer_rows() > 0) {
      if (event == hg::BandFlush::Event::TimedOut) paused_ = true;
      if (event == hg::BandFlush::Event::Resumed) paused_ = false;
      if (paused_ || event == hg::BandFlush::Event::Resumed) repaint_ = true;
    }
    report_band_event(TAG, event);
    return;
  }
  const auto* rows = pixels_ + static_cast<size_t>(first) * info_.width;
  esp_err_t err = esp_lcd_panel_draw_bitmap(panel_, 0, top, info_.width, bottom, rows);
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT || CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_3WIRE_SPI_SUPPORT
  if (err == ESP_OK && rgb_refresh_on_demand_) err = esp_lcd_rgb_panel_refresh(panel_);
#endif
  if (err != ESP_OK) ESP_LOGE(TAG, "LCD draw failed: %s", esp_err_to_name(err));
}

void BmgrDisplay::find_backlight() {
#if CONFIG_HG_BACKLIGHT_ALWAYS_ON
  return;
#endif
  if (auto set = bmgr_extra<esp_err_t (*)(void*, uint8_t)>("lcd_backlight_set_percent")) {
    if (void* handle = bmgr_device("lcd_backlight")) {
      backlight_ = [set, handle](uint8_t percent) { return set(handle, percent); };
      return;
    }
  }
#if HG_HAS_CUSTOM_M5_CORES3
  backlight_ = bmgr_cores3_backlight;
  return;
#endif
  for (const char* name : {"lcd_brightness", "lcd_backlight"}) {
#if CONFIG_ESP_BOARD_DEV_LEDC_CTRL_SUPPORT
    if (bmgr_has_device(name, "ledc_ctrl")) {
      const auto* cfg = bmgr_config<dev_ledc_ctrl_config_t>(name);
      const auto* timer = cfg ? bmgr_periph_config<periph_ledc_config_t>(cfg->ledc_name) : nullptr;
      const auto* pwm = timer ? static_cast<const periph_ledc_handle_t*>(bmgr_device(name)) : nullptr;
      if (pwm && timer->duty_resolution > 0 && timer->duty_resolution < LEDC_TIMER_BIT_MAX) {
        const uint32_t full = (1u << timer->duty_resolution) - 1u;
        backlight_ = [pwm, full](uint8_t percent) {
          const esp_err_t err = ledc_set_duty(pwm->speed_mode, pwm->channel, full * percent / 100u);
          return err == ESP_OK ? ledc_update_duty(pwm->speed_mode, pwm->channel) : err;
        };
        return;
      }
    }
#endif
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
    if (bmgr_has_device(name, "gpio_ctrl")) {
      const auto* cfg = bmgr_config<dev_gpio_ctrl_config_t>(name);
      const auto* gpio = static_cast<const periph_gpio_handle_t*>(bmgr_device(name));
      if (gpio && cfg) {
        // BMGR's GPIO wrapper also accepts mapped expander pins, e.g. GPIO65.
        backlight_ = [gpio, cfg](uint8_t percent) {
          return gpio_set_level(gpio->gpio_num, percent ? cfg->active_level : !cfg->active_level);
        };
        return;
      }
    }
#endif
    (void)name;
  }
  // Check the panel interface before calling the public API, which logs an
  // error when a panel does not expose brightness control.
  if (panel_->set_brightness) {
    backlight_ = [this](uint8_t percent) -> esp_err_t {
      if (percent) {
        const esp_err_t on = esp_lcd_panel_disp_on_off(panel_, true);
        if (on != ESP_OK && on != ESP_ERR_NOT_SUPPORTED) return on;
      }
      const esp_err_t err = esp_lcd_panel_set_brightness(panel_, 255u * percent / 100u);
      if (err != ESP_OK || percent) return err;
      const esp_err_t off = esp_lcd_panel_disp_on_off(panel_, false);
      return off == ESP_ERR_NOT_SUPPORTED ? ESP_OK : off;
    };
  }
}

void BmgrDisplay::set_backlight(uint8_t percent) {
  if (!backlight_) return;
  const esp_err_t err = backlight_(std::min<int>(percent, 100));
  if (err == ESP_ERR_NOT_SUPPORTED) {
    backlight_ = nullptr;
    info_.has_backlight = false;
  } else if (err != ESP_OK) {
    ESP_LOGW(TAG, "backlight failed: %s", esp_err_to_name(err));
  }
}

void bmgr_keep_sleep_pins() {
#if CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT
  void* button_cursor = nullptr;
  const char* button_name = nullptr;
  while (esp_board_device_iterate_name_by_type("button", &button_cursor, &button_name) == ESP_OK) {
    const auto* button = bmgr_config<dev_button_config_t>(button_name);
    if (button && button->sub_type && std::strcmp(button->sub_type, "gpio") == 0)
      keep_pin(bmgr_gpio_pin(button->sub_cfg.gpio.gpio_name));
  }
#endif
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
  if (bmgr_has_device(kTouch, "lcd_touch")) {
    if (const auto* touch = bmgr_config<dev_lcd_touch_config_t>(kTouch))
      keep_pin(touch->touch_config.int_gpio_num);
  }
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
  if (bmgr_has_device("audio_dac", "audio_codec")) {
    if (const auto* dac = bmgr_config<dev_audio_codec_config_t>("audio_dac"))
      keep_pin(dac->codec_pa_cfg.pa_pin);
  }
#endif
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
  void* cursor = nullptr;
  const char* name = nullptr;
  while (esp_board_device_iterate_name_by_type("gpio_ctrl", &cursor, &name) == ESP_OK) {
    const auto* gpio = bmgr_config<dev_gpio_ctrl_config_t>(name);
    if (const auto* pin = gpio ? bmgr_periph_config<periph_gpio_config_t>(gpio->gpio_name) : nullptr) {
      keep_pin(pin->gpio_num);
    }
  }
#endif
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_SPI_SUPPORT
  const auto* lcd = bmgr_config<dev_display_lcd_config_t>(kDisplay);
  if (lcd && lcd->sub_type && std::strcmp(lcd->sub_type, ESP_BOARD_DEVICE_LCD_SUB_TYPE_SPI) == 0) {
    const auto& spi = lcd->sub_cfg.spi;
    keep_pin(spi.io_spi_config.cs_gpio_num);
    keep_pin(spi.io_spi_config.dc_gpio_num);
    keep_pin(spi.panel_config.reset_gpio_num);
    if (const auto* cfg = bmgr_periph_config<periph_spi_config_t>(spi.spi_name)) {
      const auto& bus = cfg->spi_bus_config;
      for (int pin : {bus.sclk_io_num, bus.mosi_io_num, bus.miso_io_num, bus.quadwp_io_num, bus.quadhd_io_num})
        keep_pin(pin);
    }
  }
#endif
#if CONFIG_ESP_BOARD_DEV_LEDC_CTRL_SUPPORT
  for (const char* device : {"lcd_brightness", "lcd_backlight"}) {
    if (!bmgr_has_device(device, "ledc_ctrl")) continue;
    const auto* cfg = bmgr_config<dev_ledc_ctrl_config_t>(device);
    if (const auto* ledc = cfg ? bmgr_periph_config<periph_ledc_config_t>(cfg->ledc_name) : nullptr) keep_pin(ledc->gpio_num);
  }
#endif
#if HG_HAS_CUSTOM_LATCH_POWER
  if (const auto* cfg = bmgr_config<dev_custom_latch_power_config_t>("latch_power")) keep_pin(cfg->enable_gpio);
#endif
#if CONFIG_ESP_BOARD_PERIPH_I2C_SUPPORT
  for (const char* name : {"i2c_master", "i2c_touch"}) {
    void* active = nullptr;
    if (esp_board_periph_get_handle(name, &active) != ESP_OK) continue;
    if (const auto* bus = bmgr_periph_config<i2c_master_bus_config_t>(name)) {
      keep_pin(bus->sda_io_num);
      keep_pin(bus->scl_io_num);
    }
  }
#endif
}

bool BmgrTouch::begin(const hg::DisplayInfo& display) {
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
  if (!bmgr_has_device(kTouch, "lcd_touch")) return false;
  const auto* cfg = bmgr_config<dev_lcd_touch_config_t>(kTouch);
  if (!cfg) return false;
  const auto* device = static_cast<const dev_lcd_touch_handles_t*>(bmgr_device(kTouch));
  if (!device || !device->touch_handle) {
    if (device) release_device(kTouch);
#if CONFIG_HG_TOUCH_OPTIONAL
    ESP_LOGI(TAG, "touch device unavailable");
#else
    ESP_LOGW(TAG, "touch device unavailable");
#endif
    return false;
  }
  touch_ = device->touch_handle;
  display_ = display;
  if (cfg->chip) chip_ = cfg->chip;
  if (const auto* i2c = touch_i2c(cfg)) i2c_name_ = i2c->i2c_name;
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  if (const auto* expander = bmgr_config<dev_custom_expander_ctrl_config_t>("expander_ctrl"))
    expander_gated_ = expander->touch_int_pin >= 0;
#endif
  ungated_until_us_ = esp_timer_get_time() + 1000000;

  const int pin = cfg->touch_config.int_gpio_num;
#if CONFIG_HG_TOUCH_WAKEUP
  constexpr bool wake_on_touch = true;
#if !CONFIG_HG_TOUCH_WAKE_ACTIVE_LOW
  active_low_ = false;
#endif
#else
  constexpr bool wake_on_touch = false;
  active_low_ = cfg->touch_config.levels.interrupt == 0;
#endif
  if (!expander_gated_ && GPIO_IS_VALID_GPIO(pin) &&
      touch_->config.int_gpio_num == pin && (wake_on_touch || std::strcmp(chip_, "spd2010") == 0)) {
    const auto gpio = static_cast<gpio_num_t>(pin);
    // The touch driver configures INT. Install the callback through its API so
    // esp_lcd_touch owns ISR registration and removal for this pin.
    if (gpio_set_pull_mode(gpio, active_low_ ? GPIO_PULLUP_ONLY : GPIO_FLOATING) == ESP_OK &&
        gpio_set_intr_type(gpio, active_low_ ? GPIO_INTR_NEGEDGE : GPIO_INTR_POSEDGE) == ESP_OK &&
        esp_lcd_touch_register_interrupt_callback_with_data(touch_, &on_int, this) == ESP_OK) {
      irq_ = gpio;
      irq_pending_ = gpio_get_level(irq_) == !active_low_;
    }
  }
  TaskHandle_t task = nullptr;
  if (xTaskCreate([](void* arg) { static_cast<BmgrTouch*>(arg)->task(); },
                  "hg-touch", 4096, this, 4, &task) != pdPASS) {
    if (irq_ != GPIO_NUM_NC) esp_lcd_touch_register_interrupt_callback(touch_, nullptr);
    release_device(kTouch);
    touch_ = nullptr;
    return false;
  }
  task_ = task;
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS && CONFIG_HG_TOUCH_WAKEUP
  if (irq_ != GPIO_NUM_NC) {
    esp_pm_sleep_cbs_register_config_t callbacks{};
    callbacks.exit_cb = &on_sleep_exit;
    callbacks.exit_cb_user_arg = this;
    sleep_wake_ = esp_pm_light_sleep_register_cbs(&callbacks) == ESP_OK;
  }
#endif
  return true;
#else
  (void)display;
  return false;
#endif
}

void BmgrTouch::set_wakes(bool wakes) {
  wakes_ = wakes;
  nudge();
}

void BmgrTouch::nudge() {
  if (const auto task = task_.load()) xTaskNotifyGive(task);
}

void BmgrTouch::signal_from_isr() {
  irq_pending_ = true;
  BaseType_t woken = pdFALSE;
  if (const auto task = task_.load()) vTaskNotifyGiveFromISR(task, &woken);
  if (woken) portYIELD_FROM_ISR();
}

void BmgrTouch::on_int(esp_lcd_touch_handle_t touch) {
  auto* self = static_cast<BmgrTouch*>(touch->config.user_data);
  ++self->int_edges_;
  self->signal_from_isr();
}

esp_err_t BmgrTouch::on_sleep_exit(int64_t, void* arg) {
  auto* self = static_cast<BmgrTouch*>(arg);
  if (self->wake_armed_ && !self->quiet_ && gpio_get_level(self->irq_) == !self->active_low_) {
    self->irq_pending_ = true;
    BaseType_t woken = pdFALSE;
    if (const auto task = self->task_.load()) vTaskNotifyGiveFromISR(task, &woken);
  }
  return ESP_OK;
}

void BmgrTouch::arm_wake(bool dozing) {
  if (!sleep_wake_) return;
  const bool quiet = !wakes_;
  if (dozing == wake_armed_ && (!dozing || quiet == quiet_)) return;
  if (wake_armed_ && !quiet_) gpio_wakeup_disable(irq_);
  wake_armed_ = dozing;
  quiet_ = dozing && quiet;
  if (dozing) {
    gpio_intr_disable(irq_);
    if (!quiet) {
      gpio_wakeup_enable(irq_, active_low_ ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
      esp_sleep_enable_gpio_wakeup();
    }
  } else {
    gpio_set_intr_type(irq_, active_low_ ? GPIO_INTR_NEGEDGE : GPIO_INTR_POSEDGE);
    gpio_intr_enable(irq_);
    if (gpio_get_level(irq_) == !active_low_) irq_pending_ = true;
  }
}

void BmgrTouch::task() {
  for (;;) {
    const bool dozing = EspSystem::dozing_now();
    arm_wake(dozing && !EspSystem::sleep_held_now());
    poll();
    const uint32_t wait = wake_armed_ && !last_.touching ? 500 : dozing ? 50 : 20;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
  }
}

void BmgrTouch::poll() {
  if (!touch_ || quiet_) return;
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  if (expander_gated_ && !bmgr_expander_touch_active() &&
      (last_.touching || esp_timer_get_time() >= ungated_until_us_)) return;
#endif
  if (irq_ != GPIO_NUM_NC && !irq_pending_.exchange(false) && !last_.touching &&
      gpio_get_level(irq_) != !active_low_) return;

  ++reads_;
  esp_lcd_touch_point_data_t point{};
  uint8_t count = 0;
  const bool good = esp_lcd_touch_read_data(touch_) == ESP_OK &&
                    esp_lcd_touch_get_data(touch_, &point, &count, 1) == ESP_OK;
  if (good) {
    consecutive_errors_ = 0;
  } else {
    ++errors_;
    if (++consecutive_errors_ < 5 || !last_.touching) return;
  }
  TouchSample next = last_;
  next.touching = good && count != 0;
  if (next.touching) {
    // The touch factory already accounts for the panel orientation and offsets.
    next.x = std::min<int>(point.x, display_.width - 1);
    next.y = std::min<int>(point.y, display_.height - 1);
  }
  if ((next.touching || last_.touching) && events::post(EventType::Touch, &next, sizeof(next))) {
    last_ = next;
    ++posted_;
  }
}

hg::json::Value BmgrTouch::stats() const {
  return hg::json::Value::object().set("chip", chip_).set("reads", reads_.load())
      .set("read_errors", errors_.load()).set("error_streak", consecutive_errors_.load())
      .set("int_edges", int_edges_.load()).set("posted", posted_.load());
}

}  // namespace hgp
