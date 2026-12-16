#include "port_bmgr.hpp"

#include <algorithm>
#include <cstring>

#include "dev_audio_codec.h"
#include "esp_board_device.h"
#include "esp_board_periph.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "periph_gpio.h"
#include "speaker_queue.hpp"

namespace hgp {
namespace {

constexpr const char* TAG = "hg.codec";
constexpr char kDac[] = "audio_dac";
constexpr char kAdc[] = "audio_adc";
constexpr size_t kMicSamples = 320;
constexpr size_t kSpeakerSamples = 512;
constexpr size_t kSpeakerBuffer = 192 * 1024;
constexpr size_t kFallbackBuffer = 16 * 1024;

#if CONFIG_HG_SPEAKER_PA_RUNTIME
const periph_gpio_handle_t* speaker_pa = nullptr;
bool speaker_pa_active_low = false;
#endif

esp_codec_dev_handle_t open_codec(const char* name) {
  const auto* device = static_cast<const dev_audio_codec_handles_t*>(bmgr_device(name));
  if (!device) return nullptr;
  esp_codec_dev_sample_info_t format{};
  format.sample_rate = CodecAudio::kRate;
  format.channel = 1;
  format.channel_mask = 1;
  format.bits_per_sample = 16;
  format.mclk_multiple = 256;
  const int rc = esp_codec_dev_open(device->codec_dev, &format);
  if (rc == ESP_CODEC_DEV_OK) return device->codec_dev;
  ESP_LOGE(TAG, "could not open %s: %d", name, rc);
  esp_board_manager_deinit_device_by_name(name);
  return nullptr;
}

bool configure_dac() {
  const auto* dac = bmgr_config<dev_audio_codec_config_t>(kDac);
  if (!dac) return false;
  auto config = *dac;
  bool override_dac = false;
#if CONFIG_HG_SPEAKER_PA_RUNTIME
  void* gpio_config = nullptr;
  if (!dac->pa_peripheral.name ||
      esp_board_manager_get_periph_config(dac->pa_peripheral.name, &gpio_config) != ESP_OK || !gpio_config)
    return false;
  // The board package's GPIO default is on. Start at the inactive level.
  auto gpio = *static_cast<const periph_gpio_config_t*>(gpio_config);
  gpio.default_level = dac->codec_pa_cfg.pa_active_low;
  if (!esp_ok(esp_board_periph_override_config(dac->pa_peripheral.name, &gpio, sizeof(gpio)), TAG, "PA idle level"))
    return false;
  // ES8311's esp_codec_dev_open enables the PA along with the DAC. Keep the
  // BMGR GPIO reference, but give its level control to the playback task.
  config.codec_pa_cfg.pa_pin = -1;
  override_dac = true;
#endif
  // Board packages record the amplifier's hardware gain (7.6 dB for the
  // Mosaico's NS4150B), which esp_codec_dev subtracts from every volume step.
  // Hermes's native codec path leaves pa_gain at 0 so the 0-100% scale stays
  // consistent across builds (compare port_codec.cpp's AW88298 note).
  if (config.codec_pa_cfg.hw_gain.pa_gain != 0.0f) {
    config.codec_pa_cfg.hw_gain.pa_gain = 0.0f;
    override_dac = true;
  }
  return !override_dac || esp_ok(esp_board_device_override_config(kDac, &config, sizeof(config)), TAG, "DAC config");
}

}  // namespace

void bmgr_set_speaker_pa(bool on) {
#if CONFIG_HG_SPEAKER_PA_RUNTIME
  if (speaker_pa) gpio_set_level(speaker_pa->gpio_num, on != speaker_pa_active_low);
#else
  (void)on;
#endif
}

void CodecAudio::begin() {
  // Both directions use the same physical ES8311. Open the DAC first so the
  // codec driver's shared I2C initialization uses its reference-signal config.
  if (configure_dac()) out_ = open_codec(kDac);
  if (out_) {
#if CONFIG_HG_SPEAKER_PA_RUNTIME
    // The DAC owns this peripheral reference for the lifetime of playback.
    const auto* dac = bmgr_config<dev_audio_codec_config_t>(kDac);
    void* handle = nullptr;
    if (dac && esp_board_manager_get_periph_handle(dac->pa_peripheral.name, &handle) == ESP_OK) {
      speaker_pa = static_cast<const periph_gpio_handle_t*>(handle);
      speaker_pa_active_low = dac->codec_pa_cfg.pa_active_low;
    }
#endif
    bmgr_set_speaker_pa(false);
    esp_codec_dev_set_out_mute(out_, true);
  }
  in_ = open_codec(kAdc);
  if (in_) {
    esp_codec_dev_set_in_gain(in_, CONFIG_HG_MIC_GAIN_DB);
    const auto* adc = bmgr_config<dev_audio_codec_config_t>(kAdc);
    void* channel = nullptr;
    if (adc && esp_board_manager_get_periph_handle(adc->i2s_cfg.name, &channel) == ESP_OK)
      rx_ = static_cast<i2s_chan_handle_t>(channel);
  }
}

bool CodecMic::begin(esp_codec_dev_handle_t dev, i2s_chan_handle_t rx) {
  if (!dev) return false;
  dev_ = dev;
  rx_ = rx;
  return xTaskCreate([](void* arg) { static_cast<CodecMic*>(arg)->task(); },
                     "hg-mic", 4096, this, 6, &task_) == pdPASS;
}

bool CodecMic::start(uint32_t sample_rate) {
  if (!task_ || sample_rate != CodecAudio::kRate) return false;
  capturing_ = true;
  xTaskNotifyGive(task_);
  return true;
}

void CodecMic::task() {
  int16_t pcm[kMicSamples];
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // RX stays open on the shared codec. Discard the PCM queued before TALK.
    size_t discarded = 0;
    for (int i = 0; rx_ && i < 12; ++i) {
      if (i2s_channel_read(rx_, pcm, sizeof(pcm), &discarded, 0) != ESP_OK || !discarded) break;
    }
    while (capturing_) {
      if (esp_codec_dev_read(dev_, pcm, sizeof(pcm)) == ESP_CODEC_DEV_OK) {
        if (capturing_) events::post(EventType::Mic, pcm, sizeof(pcm));
      } else {
        vTaskDelay(1);
      }
    }
  }
}

bool CodecSpeaker::begin(esp_codec_dev_handle_t dev) {
  if (!dev) return false;
  auto* storage = static_cast<uint8_t*>(heap_caps_malloc(kSpeakerBuffer + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  buffer_ = storage ? xStreamBufferCreateStatic(kSpeakerBuffer + 1, 1, storage, &buffer_control_)
                    : xStreamBufferCreate(kFallbackBuffer, 1);
  if (!buffer_) {
    free(storage);
    return false;
  }
  dev_ = dev;
  capacity_ = xStreamBufferSpacesAvailable(buffer_);
  pa_.emplace([this](void* chunk, size_t bytes) { return xStreamBufferReceive(buffer_, chunk, bytes, 0); },
              [this] { xStreamBufferReset(buffer_); }, bmgr_set_speaker_pa);
  set_volume(70);
  if (xTaskCreate([](void* arg) { static_cast<CodecSpeaker*>(arg)->task(); },
                  "hg-spk", 4096, this, 7, &task_) == pdPASS) return true;
  pa_.reset();
  vStreamBufferDelete(buffer_);
  free(storage);
  buffer_ = nullptr;
  dev_ = nullptr;
  capacity_ = 0;
  return false;
}

bool CodecSpeaker::begin(uint32_t sample_rate) {
  if (!task_ || sample_rate != CodecAudio::kRate) return false;
  abort();
  std::lock_guard<std::mutex> lock(stream_lock_);
  open_ = true;
  return true;
}

void CodecSpeaker::write(const int16_t* samples, size_t count) {
  std::lock_guard<std::mutex> lock(stream_lock_);
  if (!open_) return;
  const size_t bytes = count * sizeof(int16_t);
  const size_t fit = hg::whole_sample_bytes(bytes, xStreamBufferSpacesAvailable(buffer_));
  dropped_ += bytes - xStreamBufferSend(buffer_, samples, fit, 0);
  xTaskNotifyGive(task_);
}

void CodecSpeaker::end() {
  std::lock_guard<std::mutex> lock(stream_lock_);
  if (!open_) return;
  open_ = false;
  draining_ = true;
  xTaskNotifyGive(task_);
}

void CodecSpeaker::abort() {
  if (!task_) return;
  std::lock_guard<std::mutex> lock(stream_lock_);
  open_ = draining_ = false;
  ++stream_id_;
  dropped_ = 0;
  pa_->abort();  // clear queued audio and turn the PA off before returning
  xTaskNotifyGive(task_);
}

bool CodecSpeaker::busy() const {
  std::lock_guard<std::mutex> lock(stream_lock_);
  return open_ || draining_;
}

void CodecSpeaker::set_volume(uint8_t percent) {
  if (dev_) esp_codec_dev_set_out_vol(dev_, std::min<int>(percent, 100));
}

void CodecSpeaker::task() {
  int16_t pcm[kSpeakerSamples];
  bool playing = false;
  uint32_t playing_id = 0;
  size_t played = 0;
  hg::SpeakerUnderruns gaps;
  for (;;) {
    uint32_t generation = 0, id = 0;
    bool draining = false;
    size_t bytes = 0;
    {
      std::lock_guard<std::mutex> lock(stream_lock_);
      id = stream_id_;
      draining = draining_;
      bytes = pa_->receive(pcm, sizeof(pcm), generation);
    }
    if (playing && playing_id != id) {
      esp_codec_dev_set_out_mute(dev_, true);
      playing = false;
      played = 0;
      gaps.finish();
    }
    const auto now = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    if (bytes) {
      if (!pa_->enable(generation)) continue;
      if (!playing) {
        vTaskDelay(pdMS_TO_TICKS(20));  // the amplifier settles while the DAC is muted
        if (!pa_->enable(generation)) continue;
        esp_codec_dev_set_out_mute(dev_, false);
        playing = true;
        playing_id = id;
      }
      gaps.resumed(now);
      if (esp_codec_dev_write(dev_, pcm, bytes) == ESP_CODEC_DEV_OK) played += bytes;
      continue;
    }
    if (draining) {
      if (playing) {
        // Three 1 KiB silence writes cover the six 240-frame mono16 DMA buffers.
        std::memset(pcm, 0, sizeof(pcm));
        for (int i = 0; i < 3; ++i) esp_codec_dev_write(dev_, pcm, sizeof(pcm));
        esp_codec_dev_set_out_mute(dev_, true);
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      std::lock_guard<std::mutex> lock(stream_lock_);
      const auto totals = gaps.finish();
      if (stream_id_ == id) {
        pa_->disable();
        draining_ = false;
        ESP_LOGI(TAG, "playback ended: %u underruns, %u ms total; %u B played, %u B dropped",
                 static_cast<unsigned>(totals.count), static_cast<unsigned>(totals.total_ms),
                 static_cast<unsigned>(played), static_cast<unsigned>(dropped_));
      }
      playing = false;
      played = 0;
    } else if (playing) {
      gaps.ran_dry(now);
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  }
}

}  // namespace hgp
