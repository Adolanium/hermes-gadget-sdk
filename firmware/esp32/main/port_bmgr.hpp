#pragma once

#include "port.hpp"
#include "port_bmgr_custom.hpp"
#include "esp_board_manager.h"
#include "esp_board_device.h"
#include "esp_board_periph.h"

namespace hgp {

bool bmgr_has_device(const char* name, const char* type);

// These helpers acquire a BMGR reference for a consumer that stays up for the
// app's lifetime. On-demand consumers release their reference explicitly.
void* bmgr_device(const char* name);
template <class T>
T* bmgr_periph(const char* name) {
  void* handle = nullptr;
  if (!name || !*name || esp_board_periph_ref_handle(name, &handle) != ESP_OK) return nullptr;
  return static_cast<T*>(handle);
}

template <class T>
const T* bmgr_periph_config(const char* name) {
  void* value = nullptr;
  return name && *name && esp_board_manager_get_periph_config(name, &value) == ESP_OK
             ? static_cast<const T*>(value) : nullptr;
}

template <class T>
const T* bmgr_config(const char* name) {
  void* value = nullptr;
  return esp_board_manager_get_device_config(name, &value) == ESP_OK ? static_cast<const T*>(value) : nullptr;
}

i2c_master_bus_handle_t bmgr_i2c(const char* name);
void bmgr_keep_sleep_pins();
void bmgr_set_speaker_pa(bool on);

class BmgrDisplay final : public hg::Display {
 public:
  void reserve_framebuffer();
  bool begin();
  const char* controller_name() const { return controller_; }
  hg::DisplayInfo info() const override { return info_; }
  uint16_t* framebuffer() override { return pixels_; }
  int framebuffer_rows() const override { return frame_rows_ < info_.height ? frame_rows_ : 0; }
  void set_frame_origin(int y) override { frame_origin_ = y; }
  bool take_redraw_request() override { return std::exchange(repaint_, false); }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;

 private:
  bool begin_panel_io(esp_lcd_panel_io_handle_t io, size_t max_bytes, bool i80);
  bool begin_dsi(bool dma2d);
  void find_backlight();

  hg::DisplayInfo info_{};
  int frame_rows_ = 0, frame_origin_ = 0;
  bool repaint_ = false, paused_ = false;
  bool rgb_refresh_on_demand_ = false;
  bool mirror_180_ = false;
  size_t flush_row_alignment_ = 1;
  const char* controller_ = "none";
  esp_lcd_panel_handle_t panel_ = nullptr;
  uint16_t* pixels_ = nullptr;
  uint16_t* bounce_ = nullptr;
  SemaphoreHandle_t done_ = nullptr;
  std::function<esp_err_t(uint8_t)> backlight_;
  std::optional<hg::BandFlush> panel_flush_;
};

class BmgrTouch {
 public:
  bool begin(const hg::DisplayInfo& display);
  const char* i2c_name() const { return i2c_name_; }
  void poll();
  void set_wakes(bool wakes);
  void nudge();
  hg::json::Value stats() const;

 private:
  static void on_int(esp_lcd_touch_handle_t touch);
  static esp_err_t on_sleep_exit(int64_t slept_us, void* arg);
  void arm_wake(bool dozing);
  void signal_from_isr();
  void task();

  esp_lcd_touch_handle_t touch_ = nullptr;
  const char* i2c_name_ = nullptr;
  const char* chip_ = "none";
  hg::DisplayInfo display_{};
  TouchSample last_{};
  gpio_num_t irq_ = GPIO_NUM_NC;
  int64_t ungated_until_us_ = 0;
  std::atomic<TaskHandle_t> task_{nullptr};
  bool expander_gated_ = false, sleep_wake_ = false, active_low_ = true;
  std::atomic<bool> irq_pending_{false}, wakes_{true}, wake_armed_{false}, quiet_{false};
  std::atomic<uint32_t> reads_{0}, errors_{0}, posted_{0}, consecutive_errors_{0}, int_edges_{0};
};

class BmgrButtons {
 public:
  void begin(bool power_key_owned);
  void poll(hg::App& app, bool cancel_with_power_key);
  bool has_talk() const;
  bool has_wake_key() const;
  bool has_cancel() const;
  bool has_scroll() const;

 private:
  struct Button {
    void* handle = nullptr;
    bool pressed = false;
    uint8_t stable = 0;
  };
  Button buttons_[5];  // TALK, CANCEL, UP, DOWN, PWR

#if HG_HAS_CUSTOM_ADC_BUTTONS
  void begin_ladder();
  void poll_ladder(hg::App& app);
  const dev_custom_adc_buttons_config_t* ladder_cfg_ = nullptr;
  adc_oneshot_unit_handle_t ladder_ = nullptr;
  adc_cali_handle_t ladder_calibration_ = nullptr;
  adc_channel_t ladder_channel_ = ADC_CHANNEL_0;
  int key_ = -1, pending_ = -1;
  int64_t key_since_us_ = 0, pending_since_us_ = 0;
  bool deferred_press_ = false, cancelled_ = false;
#endif

#if HG_HAS_CUSTOM_ROTARY_ENCODER
  void begin_encoder();
  int take_detents();
  static void encoder_edge(void* arg);
  static void encoder_b_edge(void* arg);
  void pulse(int channel);
  void* encoder_ = nullptr;
  int (*take_encoder_)(void*) = nullptr;
  gpio_num_t a_ = GPIO_NUM_NC, b_ = GPIO_NUM_NC;
  bool pulse_per_detent_ = false;
  uint8_t state_ = 0;
  int steps_ = 0, steps_per_detent_ = 4, detents_ = 0, first_ = 0;
  int64_t last_edge_us_ = INT64_MIN;
  portMUX_TYPE encoder_lock_ = portMUX_INITIALIZER_UNLOCKED;
#endif

#if HG_HAS_CUSTOM_EXPANDER_KEY || HG_HAS_CUSTOM_EXPANDER_CTRL
  int expander_pin_ = -1;
  bool expander_active_low_ = true, expander_talk_ = false;
  bool expander_pressed_ = false, expander_boot_hold_ = false, expander_seen_ = false;
#endif
};

}  // namespace hgp
