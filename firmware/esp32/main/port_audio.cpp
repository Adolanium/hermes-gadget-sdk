// I2S microphone (INMP441-style) and I2S amplifier (MAX98357A-style) on two
// separate I2S controllers, ESP-IDF 5.x standard-mode driver.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <algorithm>
#include <cstring>

#include "driver/i2s_std.h"
#include "driver/i2s_pdm.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "speaker_queue.hpp"
#if CONFIG_HG_BOARD_CARDPUTER_V11
#include "cardputer_v11.hpp"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#endif

namespace hgp {
namespace {

const char* TAG = "hg.audio";
constexpr size_t kMicChunk = 320;           // 20 ms at 16 kHz
#if CONFIG_HG_BOARD_CARDPUTER_V11
hg::AudioOwner clock_owner;
constexpr int kMic = 1, kSpeaker = 2;
constexpr gpio_num_t kClock = GPIO_NUM_43;

// IDF permits unused CLK/WS. Route just the active controller's master
// signal through the S3 matrix instead of assigning the same pad twice.
bool enable_shared(i2s_chan_handle_t handle, int owner) {
  return clock_owner.enable(owner, [&] {
    if (gpio_reset_pin(kClock) != ESP_OK || gpio_set_direction(kClock, GPIO_MODE_OUTPUT) != ESP_OK)
      return false;
    esp_rom_gpio_connect_out_signal(kClock, owner == kMic ? I2S0I_WS_OUT_IDX : I2S1O_WS_OUT_IDX, false, false);
    if (i2s_channel_enable(handle) == ESP_OK) return true;
    gpio_reset_pin(kClock);
    return false;
  });
}

void disable_shared(i2s_chan_handle_t handle, int owner) {
  if (i2s_channel_disable(handle) != ESP_OK) {
    ESP_LOGE(TAG, "cannot stop I2S, keeping clock reserved");
    return;
  }
  gpio_reset_pin(kClock);
  clock_owner.release(owner);
}
constexpr size_t kInternalBuffer = 12 * 1024;
// IDF I2S accepts milliseconds (unlike FreeRTOS queues). One write may
// cover 32 ms of 16 kHz audio, longer than the old 20 ms timeout.
constexpr uint32_t kWriteTimeoutMs = 80;
#else
constexpr size_t kInternalBuffer = 16 * 1024;
constexpr uint32_t kWriteTimeoutMs = 200;
#endif
constexpr size_t kSpeakerBuffer = 48 * 1024;  // ~1.5 s at 16 kHz; the server paces 0.5 s ahead
constexpr size_t kSpeakerChunk = 512;       // samples per I2S write

i2s_std_config_t std_config(uint32_t rate, i2s_data_bit_width_t bits, int bclk, int ws, int dout, int din) {
  i2s_std_config_t cfg = {};
  cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate);
  cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(bits, I2S_SLOT_MODE_MONO);
  cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(bclk);
  cfg.gpio_cfg.ws = static_cast<gpio_num_t>(ws);
  cfg.gpio_cfg.dout = dout < 0 ? I2S_GPIO_UNUSED : static_cast<gpio_num_t>(dout);
  cfg.gpio_cfg.din = din < 0 ? I2S_GPIO_UNUSED : static_cast<gpio_num_t>(din);
  return cfg;
}

}  // namespace

uint32_t speaker_now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void log_underruns(const char* tag, const hg::SpeakerUnderruns::Totals& t) {
  ESP_LOGI(tag, "playback ended: %u underruns, %u ms in total, longest %u ms", static_cast<unsigned>(t.count),
           static_cast<unsigned>(t.total_ms), static_cast<unsigned>(t.longest_ms));
}

// --------------------------------------------------------------------------
// Microphone

bool I2sMic::begin(const I2sMicConfig& cfg) {
  // The PDM2PCM converter only exists on I2S0 (ESP32-S3); plain I2S stays on I2S1,
  // which leaves I2S0 free for the speaker on boards that have one.
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(cfg.pdm ? I2S_NUM_0 : I2S_NUM_1, I2S_ROLE_MASTER);
#if CONFIG_HG_BOARD_CARDPUTER_V11
  if (!cfg.pdm || cfg.sck != kClock) return false;
  chan.dma_desc_num = 3;
  chan.dma_frame_num = 160;
#endif
  if (i2s_new_channel(&chan, nullptr, &rx_) != ESP_OK) return false;
  if (cfg.pdm) {
    // PDM mic (e.g. Waveshare Knob-Touch-LCD-1.8): sck = PDM clock, sd = data.
    i2s_pdm_rx_config_t pdm_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(rate_),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.clk = static_cast<gpio_num_t>(cfg.sck),
                     .din = static_cast<gpio_num_t>(cfg.sd),
                     .invert_flags = {.clk_inv = false}},
    };
#if CONFIG_HG_BOARD_CARDPUTER_V11
    pdm_cfg.gpio_cfg.clk = I2S_GPIO_UNUSED;
    pdm_cfg.slot_cfg.slot_mask = cfg.right ? I2S_PDM_SLOT_RIGHT : I2S_PDM_SLOT_LEFT;
    pdm_cfg.clk_cfg.dn_sample_mode = I2S_PDM_DSR_16S;  // 2.048 MHz PDM at 16 kHz
#endif
    if (i2s_channel_init_pdm_rx_mode(rx_, &pdm_cfg) != ESP_OK) return false;
    pdm_ = true;
  } else {
    // 24-bit samples in a 32-bit slot. INMP441 uses the left slot.
    // right selects the other slot (MSM261 with L/R tied high).
    i2s_std_config_t std_cfg = std_config(rate_, I2S_DATA_BIT_WIDTH_32BIT, cfg.sck, cfg.ws, -1, cfg.sd);
    std_cfg.slot_cfg.slot_mask = cfg.right ? I2S_STD_SLOT_RIGHT : I2S_STD_SLOT_LEFT;
    if (i2s_channel_init_std_mode(rx_, &std_cfg) != ESP_OK) return false;
  }
  if (xTaskCreate(&I2sMic::task, "hg-mic", 4096, this, 6, nullptr) != pdPASS) return false;
  ESP_LOGI(TAG, "microphone ready (%s)", pdm_ ? "pdm" : "i2s");
  return true;
}

bool I2sMic::start(uint32_t sample_rate) {
  if (!rx_) return false;
#if CONFIG_HG_BOARD_CARDPUTER_V11
  // Playback abort waits for the writer. If still busy, leave WS alone
  // and report the failure to App so the next press can retry.
  if (sample_rate != rate_ || !enable_shared(rx_, kMic)) return false;
#else
  if (sample_rate != rate_) {
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    if (i2s_channel_reconfig_std_clock(rx_, &clk) != ESP_OK) return false;
    rate_ = sample_rate;
  }
  if (i2s_channel_enable(rx_) != ESP_OK) return false;
#endif
  capturing_ = true;
  return true;
}

void I2sMic::stop() {
  if (!capturing_) return;
  capturing_ = false;
#if CONFIG_HG_BOARD_CARDPUTER_V11
  disable_shared(rx_, kMic);
#else
  i2s_channel_disable(rx_);
#endif
}

void I2sMic::task(void* arg) {
  auto* self = static_cast<I2sMic*>(arg);
  int16_t pcm[kMicChunk];
  for (;;) {
    if (!self->capturing_) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    size_t got = 0;
    if (self->pdm_) {
      // PDM decimation yields 16-bit samples straight out of the driver.
      // The onboard MEMS runs quiet: ~x4 digital gain puts speech in a
      // comfortable range for the server-side VAD/STT.
      i2s_channel_read(self->rx_, pcm, sizeof(pcm), &got, pdMS_TO_TICKS(100));
      if (got == 0) continue;
      size_t n = got / sizeof(int16_t);
      for (size_t i = 0; i < n; ++i) {
        pcm[i] = static_cast<int16_t>(std::max<int32_t>(-32768, std::min<int32_t>(32767, pcm[i] * 4)));
      }
      if (self->capturing_) events::post(EventType::Mic, pcm, n * sizeof(int16_t));
      continue;
    }
    int32_t raw[kMicChunk];
    // A read that spans DMA buffers can return ESP_ERR_TIMEOUT with part of the data in `got`
    // (seen on ESP-IDF 6.0.1): keep what arrived instead of dropping the whole read.
    i2s_channel_read(self->rx_, raw, sizeof(raw), &got, pdMS_TO_TICKS(100));
    if (got == 0) continue;
    size_t n = got / sizeof(int32_t);
    for (size_t i = 0; i < n; ++i) {
      // 24-bit sample left-aligned in 32 bits; keep the top 16 with a little gain.
      int32_t s = raw[i] >> 13;
      pcm[i] = static_cast<int16_t>(std::max<int32_t>(-32768, std::min<int32_t>(32767, s)));
    }
    if (self->capturing_) events::post(EventType::Mic, pcm, n * sizeof(int16_t));
  }
}

// --------------------------------------------------------------------------
// Speaker

bool I2sSpeaker::begin(const I2sSpeakerConfig& cfg) {
#if CONFIG_HG_BOARD_CARDPUTER_V11
  if (cfg.ws != kClock) return false;
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  chan.dma_desc_num = 3;
  chan.dma_frame_num = 128;
#else
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
#endif
  chan.auto_clear = true;  // silence on underrun instead of repeating the last buffer
  if (i2s_new_channel(&chan, &tx_, nullptr) != ESP_OK) return false;
  i2s_std_config_t std_cfg = std_config(rate_, I2S_DATA_BIT_WIDTH_16BIT, cfg.bclk, cfg.ws, cfg.dout, -1);
#if CONFIG_HG_BOARD_CARDPUTER_V11
  std_cfg.gpio_cfg.ws = I2S_GPIO_UNUSED;
#endif
  if (cfg.slot32) {
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.ws_width = 32;
  }
  if (i2s_channel_init_std_mode(tx_, &std_cfg) != ESP_OK) return false;
  uint8_t* storage = static_cast<uint8_t*>(heap_caps_malloc(kSpeakerBuffer + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  static StaticStreamBuffer_t control;
  if (storage) buffer_ = xStreamBufferCreateStatic(kSpeakerBuffer, 1, storage, &control);
  else buffer_ = xStreamBufferCreate(kInternalBuffer, 1);
  if (!buffer_) return false;
  capacity_ = storage ? kSpeakerBuffer : kInternalBuffer;
  if (xTaskCreate(&I2sSpeaker::task, "hg-spk", 4096, this, 7, nullptr) != pdPASS) return false;
  ESP_LOGI(TAG, "speaker ready");
  return true;
}

bool I2sSpeaker::begin(uint32_t sample_rate) {
  if (!tx_) return false;
  // A stream still open, draining, queued or being reset is aborted first. The speaker task
  // empties the queue for that abort() on its next pass, and audio written before then would
  // go with the old: wait for that reset, at most 6 ticks, so write() stays non-blocking. The
  // P4 speaker waits in begin() too, and as there, an idle speaker starts at once.
  if (busy() || flush_) abort();
  for (int i = 0; flush_ && i < 6; ++i) vTaskDelay(1);
#if CONFIG_HG_BOARD_CARDPUTER_V11
  // Report hardware failure synchronously, before accepting any PCM.
  // Only the writer disables TX. abort() hands it back after the reset.
  if (flush_ || enabled_) return false;
  if (sample_rate != rate_) {
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    if (i2s_channel_reconfig_std_clock(tx_, &clk) != ESP_OK) return false;
    rate_ = sample_rate;
  }
  if (!enable_shared(tx_, kSpeaker)) return false;
  enabled_ = true;
#else
  rate_ = sample_rate;  // applied by the writer task before it next enables the channel
#endif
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
  open_ = false;
  draining_ = true;
}

void I2sSpeaker::abort() {
  open_ = false;
  draining_ = false;
  flush_ = true;
#if CONFIG_HG_BOARD_CARDPUTER_V11
  // The following G0 capture must not race a last write or an in-flight enable.
  for (TickType_t i = 0; flush_ && i < pdMS_TO_TICKS(150) + 1; ++i) vTaskDelay(1);
#endif
}

bool I2sSpeaker::busy() const {
  return open_ || draining_ || (buffer_ && xStreamBufferBytesAvailable(buffer_) > 0);
}

void I2sSpeaker::task(void* arg) {
  // The writer handles all stops, including the synchronous v1.1 abort.
  auto* self = static_cast<I2sSpeaker*>(arg);
  int16_t chunk[kSpeakerChunk];
#if CONFIG_HG_BOARD_CARDPUTER_V11
  auto& enabled = self->enabled_;
#else
  bool enabled = false;
  uint32_t applied_rate = self->rate_.load();
#endif
  const auto stop = [&] {
    if (!enabled) return;
#if CONFIG_HG_BOARD_CARDPUTER_V11
    disable_shared(self->tx_, kSpeaker);
#else
    i2s_channel_disable(self->tx_);
#endif
    enabled = false;
  };
  hg::SpeakerUnderruns gaps;
  for (;;) {
    if (self->flush_) {
      gaps.finish();  // an aborted stream isn't reported
      xStreamBufferReset(self->buffer_);
      stop();
      self->flush_ = false;  // only after the reset: a write() waiting for it is not wiped
    }
    size_t got = xStreamBufferReceive(self->buffer_, chunk, sizeof(chunk), pdMS_TO_TICKS(20));
    if (self->flush_) continue;  // received while an abort() waits for its reset: old audio
    if (got == 0) {
      if (enabled && self->open_) gaps.ran_dry(speaker_now_ms());
      // A final write may have landed between the receive timeout and end().
      if (self->draining_ && !self->open_ && !xStreamBufferBytesAvailable(self->buffer_)) {
        if (enabled) {
          log_underruns(TAG, gaps.finish());
          stop();
        }
        self->draining_ = false;  // clock is now available
      }
      continue;
    }
    gaps.resumed(speaker_now_ms());
#if !CONFIG_HG_BOARD_CARDPUTER_V11
    if (!enabled) {
      uint32_t want = self->rate_.load();
      if (want != applied_rate) {
        i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(want);
        if (i2s_channel_reconfig_std_clock(self->tx_, &clk) == ESP_OK) applied_rate = want;
      }
      i2s_channel_enable(self->tx_);
      enabled = true;
    }
#endif
    size_t n = got / sizeof(int16_t);
    int vol = self->volume_.load();
    for (size_t i = 0; i < n; ++i) chunk[i] = static_cast<int16_t>(chunk[i] * vol / 100);
    size_t written = 0;
    // The timeout is in ms, not ticks: one shorter than a DMA buffer (15 ms at 16 kHz) drops samples.
    i2s_channel_write(self->tx_, chunk, n * sizeof(int16_t), &written, kWriteTimeoutMs);
  }
}

}  // namespace hgp
