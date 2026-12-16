#pragma once

#include "port.hpp"

#include "esp_board_manager.h"

namespace hgp {

// Successful devices stay initialized for the lifetime of the app.
void* bmgr_device(const char* name);
i2c_master_bus_handle_t bmgr_i2c(const char* name);
void bmgr_set_speaker_pa(bool on);

template <class T>
const T* bmgr_config(const char* name) {
  void* config = nullptr;
  return esp_board_manager_get_device_config(name, &config) == ESP_OK ? static_cast<const T*>(config) : nullptr;
}

class BmgrDisplay final : public hg::Display {
 public:
  bool begin();
  const char* controller_name() const { return controller_; }
  hg::DisplayInfo info() const override { return info_; }
  uint16_t* framebuffer() override { return pixels_; }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;

 private:
  hg::DisplayInfo info_{};
  const char* controller_ = "none";
  esp_lcd_panel_handle_t panel_ = nullptr;
  uint16_t* pixels_ = nullptr;
  uint16_t* bounce_ = nullptr;
  SemaphoreHandle_t done_ = nullptr;
  std::optional<hg::BandFlush> bands_;
  bool panel_on_ = true;
};

class BmgrTouch {
 public:
  bool begin(const hg::DisplayInfo& display);
  hg::json::Value stats() const;

 private:
  static void on_int(esp_lcd_touch_handle_t touch);
  void task();

  esp_lcd_touch_handle_t touch_ = nullptr;
  hg::DisplayInfo display_{};
  const char* chip_ = "none";
  int irq_ = -1;
  bool active_level_ = false;
  std::atomic<TaskHandle_t> task_{nullptr};
  std::atomic<bool> irq_pending_{false};
  std::atomic<uint32_t> reads_{0}, errors_{0}, consecutive_errors_{0}, int_edges_{0}, posted_{0};
};

class BmgrButtons {
 public:
  bool begin();
  void poll(hg::App& app);
  bool has_talk() const { return talk_ != nullptr; }

 private:
  void* talk_ = nullptr;
  bool pressed_ = false;
  uint8_t stable_ = 0;
};

class CodecAudio {
 public:
  static constexpr uint32_t kRate = 24000;
  void begin();
  esp_codec_dev_handle_t in() const { return in_; }
  esp_codec_dev_handle_t out() const { return out_; }
  i2s_chan_handle_t rx() const { return rx_; }

 private:
  esp_codec_dev_handle_t in_ = nullptr, out_ = nullptr;
  i2s_chan_handle_t rx_ = nullptr;
};

class CodecMic final : public hg::AudioIn {
 public:
  bool begin(esp_codec_dev_handle_t dev, i2s_chan_handle_t rx);
  bool start(uint32_t sample_rate) override;
  void stop() override { capturing_ = false; }

 private:
  void task();
  esp_codec_dev_handle_t dev_ = nullptr;
  i2s_chan_handle_t rx_ = nullptr;
  TaskHandle_t task_ = nullptr;
  std::atomic<bool> capturing_{false};
};

class CodecSpeaker final : public hg::AudioOut {
 public:
  bool begin(esp_codec_dev_handle_t dev);
  bool begin(uint32_t sample_rate) override;
  void write(const int16_t* samples, size_t count) override;
  void end() override;
  void abort() override;
  bool busy() const override;
  void set_volume(uint8_t percent) override;
  size_t buffer_bytes() const override { return capacity_; }

 private:
  void task();
  esp_codec_dev_handle_t dev_ = nullptr;
  StreamBufferHandle_t buffer_ = nullptr;
  StaticStreamBuffer_t buffer_control_{};
  TaskHandle_t task_ = nullptr;
  std::optional<hg::SpeakerPa> pa_;
  size_t capacity_ = 0;
  mutable std::mutex stream_lock_;
  uint32_t stream_id_ = 0;
  bool open_ = false, draining_ = false;
  size_t dropped_ = 0;
};

}  // namespace hgp
