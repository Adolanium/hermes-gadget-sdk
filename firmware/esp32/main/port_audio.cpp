// Raw PCM capture and playback on Board Manager I2S peripherals.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <type_traits>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "port_bmgr.hpp"
#include "speaker_queue.hpp"
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
#include "dev_audio_codec.h"
#endif

namespace hgp {
namespace {

const char* TAG = "hg.audio";
constexpr size_t kMicChunk = 320;           // 20 ms at 16 kHz
constexpr size_t kSpeakerBuffer = 48 * 1024;  // ~1.5 s at 16 kHz; the server paces 0.5 s ahead
constexpr size_t kSpeakerChunk = 512;       // samples per I2S write

const char* raw_i2s_name(bool input) {
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
  const char* codec = input ? "audio_adc" : "audio_dac";
  if (bmgr_has_device(codec, "audio_codec")) {
    const auto* cfg = bmgr_config<dev_audio_codec_config_t>(codec);
    if (cfg && cfg->chip && std::strcmp(cfg->chip, "internal") != 0 && std::strcmp(cfg->chip, "none") != 0)
      return nullptr;
  }
#endif
  const char* named = input ? "i2s_audio_in" : "i2s_audio_out";
  if (esp_board_manager_check_name(named)) return named;
  const char* alternate = input ? "i2s_mic" : "i2s_spk";
  return esp_board_manager_check_name(alternate) ? alternate : nullptr;
}

auto acquire_i2s(const char* name) {
  using Channel = std::remove_pointer_t<i2s_chan_handle_t>;
  auto release = [name](Channel*) { esp_ok(esp_board_periph_unref_handle(name), TAG, name); };
  return std::unique_ptr<Channel, decltype(release)>(bmgr_periph<Channel>(name), release);
}

bool idle_channel(i2s_chan_handle_t channel) {
  i2s_chan_info_t info{};
  return esp_ok(i2s_channel_get_info(channel, &info), TAG, "getting I2S state") &&
         (!info.is_enabled || esp_ok(i2s_channel_disable(channel), TAG, "disabling I2S"));
}

bool set_capture_rate(i2s_chan_handle_t channel, uint32_t rate) {
  i2s_chan_info_t info{};
  if (!esp_ok(i2s_channel_get_info(channel, &info), TAG, "getting I2S configuration") || !info.mode_cfg) return false;
  if (info.mode == I2S_COMM_MODE_STD) {
    auto clock = static_cast<const i2s_std_config_t*>(info.mode_cfg)->clk_cfg;
    clock.sample_rate_hz = rate;
    return esp_ok(i2s_channel_reconfig_std_clock(channel, &clock), TAG, "setting I2S clock");
  }
#if CONFIG_SOC_I2S_SUPPORTS_PDM_RX
  if (info.mode == I2S_COMM_MODE_PDM) {
    auto clock = static_cast<const i2s_pdm_rx_config_t*>(info.mode_cfg)->clk_cfg;
    clock.sample_rate_hz = rate;
    return esp_ok(i2s_channel_reconfig_pdm_rx_clock(channel, &clock), TAG, "setting PDM clock");
  }
#endif
  return false;
}

}  // namespace

uint32_t speaker_now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void log_underruns(const char* tag, const hg::SpeakerUnderruns::Totals& t) {
  ESP_LOGI(tag, "playback ended: %u underruns, %u ms in total, longest %u ms", static_cast<unsigned>(t.count),
           static_cast<unsigned>(t.total_ms), static_cast<unsigned>(t.longest_ms));
}

// --------------------------------------------------------------------------
// Microphone

bool I2sMic::init() {
  const char* name = raw_i2s_name(true);
  if (!name) return false;
  auto channel = acquire_i2s(name);
  auto* rx = channel.get();
  i2s_chan_info_t info{};
  if (!rx || !esp_ok(i2s_channel_get_info(rx, &info), TAG, "getting microphone configuration") ||
      !info.mode_cfg || info.dir != I2S_DIR_RX) return false;

  if (info.mode == I2S_COMM_MODE_STD) {
    const auto& cfg = *static_cast<const i2s_std_config_t*>(info.mode_cfg);
    // BMGR's slot configuration selects the microphone wired to the left or right slot.
    const auto bits = cfg.slot_cfg.data_bit_width;
    wide_ = bits == I2S_DATA_BIT_WIDTH_32BIT;
    if (cfg.slot_cfg.slot_mode != I2S_SLOT_MODE_MONO || (!wide_ && bits != I2S_DATA_BIT_WIDTH_16BIT)) {
      ESP_LOGE(TAG, "unsupported microphone format on %s", name);
      return false;
    }
    rate_ = cfg.clk_cfg.sample_rate_hz;
    sample_shift_ = CONFIG_HG_I2S_MIC_SAMPLE_SHIFT;
    // A BMGR STD RX can have an unwired TX channel supplying BCLK and LRCK.
    if (cfg.gpio_cfg.dout == I2S_GPIO_UNUSED) clock_tx_ = info.pair_chan;
#if CONFIG_SOC_I2S_SUPPORTS_PDM_RX
  } else if (info.mode == I2S_COMM_MODE_PDM) {
    const auto& cfg = *static_cast<const i2s_pdm_rx_config_t*>(info.mode_cfg);
    pdm_ = true;
    rate_ = cfg.clk_cfg.sample_rate_hz;
    pdm_gain_ = CONFIG_HG_I2S_MIC_PDM_GAIN;
#endif
  } else {
    ESP_LOGE(TAG, "unsupported microphone mode on %s", name);
    return false;
  }
  if (!idle_channel(rx) || (clock_tx_ && !idle_channel(clock_tx_))) return false;
  rx_ = rx;
  if (xTaskCreate(&I2sMic::task, "hg-mic", 4096, this, 6, nullptr) != pdPASS) {
    rx_ = nullptr;
    clock_tx_ = nullptr;
    return false;
  }
  channel.release();
  ESP_LOGI(TAG, "microphone ready (%s)", this->name());
  return true;
}

bool I2sMic::start(uint32_t sample_rate) {
  if (!rx_) return false;
  if (capturing_) return sample_rate == rate_;
  if (sample_rate != rate_) {
    if (!set_capture_rate(rx_, sample_rate)) return false;
    if (clock_tx_ && !set_capture_rate(clock_tx_, sample_rate)) {
      set_capture_rate(rx_, rate_);
      return false;
    }
    rate_ = sample_rate;
  }
  if (clock_tx_ && !esp_ok(i2s_channel_enable(clock_tx_), TAG, "enabling microphone clock")) return false;
  if (!esp_ok(i2s_channel_enable(rx_), TAG, "enabling microphone")) {
    if (clock_tx_) idle_channel(clock_tx_);
    return false;
  }
  capturing_ = true;
  return true;
}

void I2sMic::stop() {
  if (!capturing_) return;
  capturing_ = false;
  idle_channel(rx_);
  if (clock_tx_) idle_channel(clock_tx_);
}

void I2sMic::task(void* arg) {
  auto* self = static_cast<I2sMic*>(arg);
  int16_t pcm[kMicChunk];
  int32_t raw[kMicChunk];
  for (;;) {
    if (!self->capturing_) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    const size_t width = self->wide_ ? sizeof(raw[0]) : sizeof(pcm[0]);
    void* data = self->wide_ ? static_cast<void*>(raw) : static_cast<void*>(pcm);
    size_t got = 0;
    // A timeout may return a partial read spanning DMA buffers.
    i2s_channel_read(self->rx_, data, kMicChunk * width, &got, 100);
    if (got == 0) continue;
    const size_t n = got / width;
    for (size_t i = 0; i < n; ++i) {
      // MEMS samples are left-aligned in the wider slot. The PDM peripheral
      // decimates to PCM16 before applying the profile's digital gain here.
      const int32_t sample = self->wide_ ? raw[i] >> self->sample_shift_ : pcm[i] * self->pdm_gain_;
      pcm[i] = static_cast<int16_t>(std::clamp<int32_t>(sample, INT16_MIN, INT16_MAX));
    }
    if (self->capturing_) events::post(EventType::Mic, pcm, n * sizeof(int16_t));
  }
}

// --------------------------------------------------------------------------
// Speaker

bool I2sSpeaker::init() {
  const char* name = raw_i2s_name(false);
  if (!name) return false;
#if CONFIG_HG_SPEAKER_PA_RUNTIME
  pa_runtime_ = true;
  bmgr_set_speaker_pa(false);
#endif
  auto channel = acquire_i2s(name);
  auto* tx = channel.get();
  i2s_chan_info_t info{};
  if (!tx || !esp_ok(i2s_channel_get_info(tx, &info), TAG, "getting speaker configuration") ||
      !info.mode_cfg || info.mode != I2S_COMM_MODE_STD || info.dir != I2S_DIR_TX) return false;
  const auto& cfg = *static_cast<const i2s_std_config_t*>(info.mode_cfg);
  if (cfg.slot_cfg.data_bit_width != I2S_DATA_BIT_WIDTH_16BIT) {
    ESP_LOGE(TAG, "unsupported speaker format on %s", name);
    return false;
  }
  // Frame alignment comes from the peripheral's configured I2S slots.
  stereo_ = cfg.slot_cfg.slot_mode == I2S_SLOT_MODE_STEREO;
  clock_ = cfg.clk_cfg;
  rate_ = clock_.sample_rate_hz;
  if (!idle_channel(tx)) return false;
  uint8_t* storage = static_cast<uint8_t*>(heap_caps_malloc(kSpeakerBuffer + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  static StaticStreamBuffer_t control;
  if (storage) buffer_ = xStreamBufferCreateStatic(kSpeakerBuffer, 1, storage, &control);
  else buffer_ = xStreamBufferCreate(16 * 1024, 1);
  if (!buffer_) {
    free(storage);
    return false;
  }
  capacity_ = storage ? kSpeakerBuffer : 16 * 1024;
  tx_ = tx;
  if (xTaskCreate(&I2sSpeaker::task, "hg-spk", 4096, this, 7, nullptr) != pdPASS) {
    vStreamBufferDelete(buffer_);
    free(storage);
    buffer_ = nullptr;
    tx_ = nullptr;
    capacity_ = 0;
    return false;
  }
  channel.release();
#if !CONFIG_HG_SPEAKER_PA_RUNTIME
  bmgr_set_speaker_pa(true);
#endif
  ESP_LOGI(TAG, "speaker ready (%s)", stereo_ ? "stereo" : "mono");
  return true;
}

bool I2sSpeaker::begin(uint32_t sample_rate) {
  if (!tx_) return false;
  if (busy()) abort();
  // Wait for the writer to reset the queue before accepting a new stream.
  for (int i = 0; flush_ && i < 5; ++i) vTaskDelay(pdMS_TO_TICKS(10));
  if (flush_) {
    ESP_LOGW(TAG, "speaker flush did not finish before new stream");
    return false;
  }
  rate_ = sample_rate;  // applied by the writer task before it next enables the channel
  open_ = true;
  draining_ = false;
  return true;
}

void I2sSpeaker::write(const int16_t* samples, size_t count) {
  if (!open_) return;
  size_t bytes = count * sizeof(int16_t);
  // The app task is the only writer, so the room can only grow before the send.
  size_t fit = hg::whole_sample_bytes(bytes, xStreamBufferSpacesAvailable(buffer_));
  size_t sent = xStreamBufferSend(buffer_, samples, fit, 0);
  if (sent < bytes) ESP_LOGW(TAG, "playback buffer full, dropped %u bytes", static_cast<unsigned>(bytes - sent));
}

void I2sSpeaker::end() {
  draining_ = true;
  open_ = false;
}

void I2sSpeaker::abort() {
  open_ = false;
  draining_ = false;
  flush_ = true;
}

bool I2sSpeaker::busy() const {
  return open_ || draining_ || flush_ || (buffer_ && xStreamBufferBytesAvailable(buffer_) > 0);
}

void I2sSpeaker::task(void* arg) {
  // Owns every channel state change (enable, disable, clock) so the app task never races it.
  auto* self = static_cast<I2sSpeaker*>(arg);
  int16_t chunk[kSpeakerChunk];
  int16_t stereo[kSpeakerChunk];
  bool enabled = false;
  uint32_t applied_rate = self->clock_.sample_rate_hz;
  hg::SpeakerUnderruns gaps;
  for (;;) {
    if (self->flush_) {
      gaps.finish();  // an aborted stream isn't reported
      xStreamBufferReset(self->buffer_);
      if (enabled) {
        idle_channel(self->tx_);
        if (self->pa_runtime_) bmgr_set_speaker_pa(false);
        enabled = false;
      }
      self->flush_ = false;  // only after the reset: a write() waiting for it is not wiped
    }
    size_t got = xStreamBufferReceive(self->buffer_, chunk, sizeof(chunk), pdMS_TO_TICKS(20));
    if (self->flush_) continue;  // received while an abort() waits for its reset: old audio
    if (got == 0) {
      if (enabled && self->open_) gaps.ran_dry(speaker_now_ms());
      if (self->draining_ && !self->open_) {
        if (enabled) {
          log_underruns(TAG, gaps.finish());
          idle_channel(self->tx_);
          if (self->pa_runtime_) bmgr_set_speaker_pa(false);
          enabled = false;
        }
        self->draining_ = false;
      }
      continue;
    }
    gaps.resumed(speaker_now_ms());
    if (!enabled) {
      uint32_t want = self->rate_.load();
      if (want != applied_rate) {
        auto clock = self->clock_;
        clock.sample_rate_hz = want;
        if (!esp_ok(i2s_channel_reconfig_std_clock(self->tx_, &clock), TAG, "setting speaker clock")) continue;
        applied_rate = want;
      }
      if (self->pa_runtime_) bmgr_set_speaker_pa(true);
      if (!esp_ok(i2s_channel_enable(self->tx_), TAG, "enabling speaker")) {
        if (self->pa_runtime_) bmgr_set_speaker_pa(false);
        continue;
      }
      enabled = true;
    }
    size_t n = got / sizeof(int16_t);
    int vol = self->volume_.load();
    for (size_t i = 0; i < n; ++i) chunk[i] = static_cast<int16_t>(chunk[i] * vol / 100);
    auto write = [self](const int16_t* samples, size_t count) {
      size_t written = 0;
      const size_t requested = count * sizeof(*samples);
      const esp_err_t err = i2s_channel_write(self->tx_, samples, requested, &written, 200);
      if (err != ESP_OK || written != requested) {
        ESP_LOGW(TAG, "I2S short write: requested=%u written=%u err=%s",
                 static_cast<unsigned>(requested), static_cast<unsigned>(written), esp_err_to_name(err));
      }
    };
    if (self->stereo_) {
      size_t offset = 0;
      while (offset < n && !self->flush_) {
        const size_t consumed = hg::mono_to_stereo(chunk + offset, n - offset, stereo, kSpeakerChunk);
        write(stereo, consumed * 2);
        offset += consumed;
      }
    } else {
      write(chunk, n);
    }
  }
}

}  // namespace hgp
