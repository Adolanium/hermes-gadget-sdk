// PCM capture and playback through Board Manager codec devices.
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "dev_audio_codec.h"
#include "es7243_adc.h"
#include "esp_board_device.h"
#include "esp_board_periph.h"
#include "mic_power.hpp"
#include "port_bmgr.hpp"
#include "speaker_queue.hpp"
#include "ws185.hpp"

namespace hgp {
namespace {

const char* TAG = "hg.codec";
constexpr size_t kMicChunk = 320;             // about 13 ms at 24 kHz
constexpr size_t kSpeakerBuffer = 192 * 1024;  // absorbs WiFi-burst backlog without dropping; PSRAM, 8 MB free
constexpr size_t kSpeakerChunk = 512;         // samples per codec write

constexpr char kAdc[] = "audio_adc";
constexpr char kDac[] = "audio_dac";
constexpr char kEs8311[] = "es8311";
constexpr char kEs8389[] = "es8389";
constexpr char kEs7243e[] = "es7243e";
constexpr char kEs7243[] = "es7243";

bool named(const char* value) { return value && *value; }

bool chip_is(const dev_audio_codec_config_t* cfg, const char* chip) {
  return cfg && cfg->chip && std::strcmp(cfg->chip, chip) == 0;
}

const dev_audio_codec_config_t* codec_config(const char* name) {
  return bmgr_has_device(name, "audio_codec") ? bmgr_config<dev_audio_codec_config_t>(name) : nullptr;
}

bool shared_codec_chip(const dev_audio_codec_config_t* dac, const dev_audio_codec_config_t* adc) {
  return dac && named(dac->chip) && chip_is(adc, dac->chip) &&
         named(dac->i2c_cfg.name) && named(adc->i2c_cfg.name) &&
         std::strcmp(dac->i2c_cfg.name, adc->i2c_cfg.name) == 0 &&
         dac->i2c_cfg.address == adc->i2c_cfg.address;
}

bool es8311_duplex(const dev_audio_codec_config_t* dac, const dev_audio_codec_config_t* adc) {
  return chip_is(dac, kEs8311) && shared_codec_chip(dac, adc) && adc->adc_enabled && dac->dac_enabled &&
         !dac->codec_dac_cfg.ref_enable && adc->data_if_type == DEV_AUDIO_CODEC_DATA_IF_TYPE_I2S &&
         dac->data_if_type == DEV_AUDIO_CODEC_DATA_IF_TYPE_I2S;
}

// The native codec device takes one I2S peripheral name. Hermes's duplex codec
// uses the separately named RX and TX directions with one ES8311 register lifecycle.
struct DuplexCodec : dev_audio_codec_handles_t {
  DuplexCodec() : dev_audio_codec_handles_t{} { tx_aux_out_io = -1; }

  const char* names[5] = {};  // TX, RX, I2C and optional PA and reset GPIOs
  size_t count = 0;
  i2s_chan_handle_t rx = nullptr;

  void* ref(const char* name) {
    void* handle = nullptr;
    if (!named(name) || count == sizeof(names) / sizeof(names[0]) ||
        !esp_ok(esp_board_periph_ref_handle(name, &handle), TAG, name)) return nullptr;
    names[count++] = name;
    return handle;
  }

  ~DuplexCodec() {
    if (codec_dev) esp_codec_dev_delete(codec_dev);
    if (codec_if) audio_codec_delete_codec_if(codec_if);
    if (ctrl_if) audio_codec_delete_ctrl_if(ctrl_if);
    if (gpio_if) audio_codec_delete_gpio_if(gpio_if);
    if (data_if) audio_codec_delete_data_if(data_if);
    while (count) {
      const char* name = names[--count];
      esp_ok(esp_board_periph_unref_handle(name), TAG, name);
    }
  }
};

int init_duplex_codec(void* config, int size, void** handle) {
  if (!config || size != sizeof(dev_audio_codec_config_t) || !handle) return ESP_ERR_INVALID_ARG;
  const auto& dac = *static_cast<const dev_audio_codec_config_t*>(config);
  const auto* adc = bmgr_config<dev_audio_codec_config_t>(kAdc);
  if (!es8311_duplex(&dac, adc)) {
    ESP_LOGE(TAG, "duplex codec configuration must identify one codec on one I2C bus");
    return ESP_ERR_INVALID_ARG;
  }

  std::unique_ptr<DuplexCodec> codec(new (std::nothrow) DuplexCodec);
  if (!codec) return ESP_ERR_NO_MEM;
  // Bring up the TX clocks before probing or writing codec registers.
  auto* tx = static_cast<i2s_chan_handle_t>(codec->ref(dac.i2s_cfg.name));
  auto* rx = static_cast<i2s_chan_handle_t>(codec->ref(adc->i2s_cfg.name));
  i2s_chan_info_t tx_info{}, rx_info{};
  if (!tx || !rx || i2s_channel_get_info(tx, &tx_info) != ESP_OK || i2s_channel_get_info(rx, &rx_info) != ESP_OK ||
      tx_info.dir != I2S_DIR_TX || rx_info.dir != I2S_DIR_RX || rx_info.pair_chan != tx) {
    ESP_LOGE(TAG, "duplex codec requires paired I2S channels");
    return ESP_ERR_INVALID_STATE;
  }
  codec->rx = rx;
  audio_codec_i2s_cfg_t i2s{};
  i2s.port = tx_info.id;
  i2s.rx_handle = rx;
  i2s.tx_handle = tx;
  i2s.clk_src = dac.i2s_cfg.clk_src;
  codec->data_if = audio_codec_new_i2s_data(&i2s);
  if (!codec->data_if) return ESP_FAIL;

  audio_codec_i2c_cfg_t i2c{};
  i2c.addr = dac.i2c_cfg.address;
  i2c.clock_speed_hz = dac.i2c_cfg.frequency;
  i2c.bus_handle = codec->ref(dac.i2c_cfg.name);
  if (!i2c.bus_handle) return ESP_ERR_NOT_FOUND;
  codec->ctrl_if = audio_codec_new_i2c_ctrl(&i2c);
  if (!codec->ctrl_if) return ESP_FAIL;

  auto pa = dac.codec_pa_cfg;
  if (pa.hw_gain.pa_voltage <= 0) pa.hw_gain.pa_voltage = 5.0f;
#if CONFIG_HG_SPEAKER_PA_RUNTIME
  pa.pa_pin = -1;
#endif
  if (pa.pa_pin >= 0 && !codec->ref(dac.pa_peripheral.name)) return ESP_ERR_NOT_FOUND;
  if (dac.codec_reset_cfg.reset_pin >= 0 && !codec->ref(dac.reset_peripheral.name)) return ESP_ERR_NOT_FOUND;
  if (pa.pa_pin >= 0 || dac.codec_reset_cfg.reset_pin >= 0) {
    codec->gpio_if = audio_codec_new_gpio();
    if (!codec->gpio_if) return ESP_FAIL;
  }

  audio_codec_cfg_t hw{};
  hw.ctrl_if = codec->ctrl_if;
  hw.gpio_if = codec->gpio_if;
  hw.sys_cfg = dac.codec_sys_cfg;
  hw.adc_cfg = adc->codec_adc_cfg;
  hw.dac_cfg = dac.codec_dac_cfg;
  hw.pa_cfg = pa;
  hw.reset_cfg = dac.codec_reset_cfg;
  hw.int_cfg = dac.codec_int_cfg;
  codec->codec_if = audio_codec_new(dac.chip, &hw, sizeof(hw));
  if (!codec->codec_if) return ESP_FAIL;

  esp_codec_dev_cfg_t dev{};
  dev.codec_if = codec->codec_if;
  dev.data_if = codec->data_if;
  dev.dev_type = ESP_CODEC_DEV_TYPE_IN_OUT;
  codec->codec_dev = esp_codec_dev_new(&dev);
  if (!codec->codec_dev) return ESP_FAIL;
  *handle = static_cast<dev_audio_codec_handles_t*>(codec.release());
  return ESP_OK;
}

int deinit_duplex_codec(void* handle) {
  delete static_cast<DuplexCodec*>(static_cast<dev_audio_codec_handles_t*>(handle));
  return ESP_OK;
}

esp_codec_dev_handle_t open_codec(const char* name, esp_codec_dev_handle_t dev, const esp_codec_dev_sample_info_t& format) {
  if (!dev) return nullptr;
  auto fs = format;
  const int status = esp_codec_dev_open(dev, &fs);
  if (status == ESP_CODEC_DEV_OK) return dev;
  ESP_LOGE(TAG, "opening %s at %u Hz failed: %d", name, static_cast<unsigned>(fs.sample_rate), status);
  esp_ok(esp_board_manager_deinit_device_by_name(name), TAG, "releasing unopened codec");
  return nullptr;
}

void mute_speaker(esp_codec_dev_handle_t dev, uint8_t volume, bool fade_ramp) {
  esp_codec_dev_set_out_vol(dev, volume);
  esp_codec_dev_set_out_mute(dev, true);
  if (fade_ramp && esp_codec_dev_write_reg(dev, 0x37, 0x38) != ESP_CODEC_DEV_OK) {
    ESP_LOGW(TAG, "could not set the ES8311 DAC fade ramp");
  }
}

}  // namespace

// --------------------------------------------------------------------------
// Codecs

bool CodecAudio::begin() {
  if (out_ || in_) return true;
  const auto* dac = codec_config(kDac);
  const auto* adc = codec_config(kAdc);
  if (!dac && !adc) return false;
  // ES8389 without external MCLK derives clocks from BCLK (Ratio=64, 4x16-bit TDM frame)
  // and its coeff_div table supports 8/16/44.1/48 kHz.
  const bool es8389_no_mclk = (dac && chip_is(dac, kEs8389) && dac->codec_sys_cfg.no_mclk) ||
                              (adc && chip_is(adc, kEs8389) && adc->codec_sys_cfg.no_mclk);
  rate_ = es8389_no_mclk ? 16000 : kRate;
  esp_codec_dev_sample_info_t fs{};
  fs.sample_rate = rate_;
#if CONFIG_HG_CODEC_STEREO32
  fs.channel = 2;
  fs.channel_mask = 3;
  fs.bits_per_sample = 32;
#else
  fs.channel = 1;
  fs.channel_mask = 1;
  fs.bits_per_sample = 16;
#endif
  fs.mclk_multiple = 256;
  out_format_ = fs;
  auto in_fs = fs;
#if CONFIG_HG_CODEC_MIC_RIGHT_SLOT && !CONFIG_HG_CODEC_STEREO32
  in_fs.channel = 2;
  in_fs.channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
#elif !CONFIG_HG_CODEC_STEREO32
  if (es8389_no_mclk) {
    in_fs.channel = 4;
    in_fs.channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0);
  }
#endif

  i2s_chan_handle_t mic_rx = nullptr;
  const bool duplex = es8311_duplex(dac, adc);
  if (duplex) {
    if (!esp_ok(esp_board_device_set_ops(kDac, init_duplex_codec, deinit_duplex_codec), TAG, "registering duplex codec")) {
      return false;
    }
    const auto* device = static_cast<dev_audio_codec_handles_t*>(bmgr_device(kDac));
    if (device) {
      out_ = open_codec(kDac, device->codec_dev, fs);
      in_ = out_;
      if (in_) mic_rx = static_cast<const DuplexCodec*>(device)->rx;
    }
  } else {
    if (dac && dac->dac_enabled && !chip_is(dac, "internal") && !chip_is(dac, "none")) {
      const auto* device = static_cast<dev_audio_codec_handles_t*>(bmgr_device(kDac));
      if (device) out_ = open_codec(kDac, device->codec_dev, fs);
    }
    if (adc && adc->adc_enabled && !chip_is(adc, "internal") && !chip_is(adc, "none")) {
      const auto* device = static_cast<dev_audio_codec_handles_t*>(bmgr_device(kAdc));
      if (device) in_ = open_codec(kAdc, device->codec_dev, in_fs);
      if (in_ && adc->data_if_type == DEV_AUDIO_CODEC_DATA_IF_TYPE_I2S) {
        void* channel = nullptr;
        if (esp_board_periph_get_handle(adc->i2s_cfg.name, &channel) == ESP_OK) {
          mic_rx = static_cast<i2s_chan_handle_t>(channel);
        }
      }
    }
  }
  if (out_) {
    speaker_name_ = dac->chip;
#if CONFIG_HG_CODEC_DAC_FADE_RAMP
    mute_speaker(out_, 70, chip_is(dac, kEs8311));
#else
    mute_speaker(out_, 70, false);
#endif
  }
  if (in_) {
    mic_name_ = adc->chip;
    uint16_t effective_addr = 0;
    if (chip_is(adc, kEs7243e) &&
        esp_board_device_get_i2c_effective_addr(kAdc, &effective_addr) == ESP_OK &&
        effective_addr == ES7243_CODEC_DEFAULT_ADDR) {
      mic_name_ = kEs7243;
    }
    esp_codec_dev_set_in_gain(in_, CONFIG_HG_MIC_GAIN_DB);
  }
  const bool shared_chip = shared_codec_chip(dac, adc);
  mic_link_ = {in_ && in_ != out_ && !shared_chip, mic_rx, duplex ? fs : in_fs, CONFIG_HG_MIC_GAIN_DB};
  if (out_ || in_) ESP_LOGI(TAG, "codecs: speaker %s, microphone %s", speaker_name_, mic_name_);
  return out_ || in_;
}

// --------------------------------------------------------------------------
// Microphone

bool CodecMic::begin(esp_codec_dev_handle_t dev, bool rmnm, const CodecAudio::MicLink& link) {
  if (!dev) return false;
  if (rmnm) {
    raw_ = static_cast<int16_t*>(heap_caps_malloc(kMicChunk * 4 * sizeof(int16_t), MALLOC_CAP_8BIT));
    if (!raw_) {
      if (link.switchable) esp_codec_dev_close(dev);
      return false;
    }
  }
  dev_ = dev;
  link_ = link;
  rmnm_ = rmnm;
  if (xTaskCreate(&CodecMic::task, "hg-mic", 4096, this, 6, &task_) == pdPASS) return true;
  if (link.switchable) esp_codec_dev_close(dev);
  free(raw_);
  raw_ = nullptr;
  dev_ = nullptr;
  return false;
}

bool CodecMic::start(uint32_t sample_rate) {
  if (!dev_) return false;
  const uint32_t expected = link_.format.sample_rate ? link_.format.sample_rate : CodecAudio::kRate;
  if (sample_rate != expected) {
    ESP_LOGW(TAG, "microphone runs at %u Hz only", static_cast<unsigned>(expected));
    return false;
  }
  capturing_ = true;
  if (task_) xTaskNotifyGive(task_);  // wakes a powered-down mic task
  return true;
}

void CodecMic::task(void* arg) {
  auto* self = static_cast<CodecMic*>(arg);
  int16_t pcm[kMicChunk];
  // The microphone ADC runs only while something records (hg::MicPower).
  struct Ops {
    CodecMic* mic;
    bool power_up() {
      esp_codec_dev_sample_info_t fs = mic->link_.format;
      if (esp_codec_dev_open(mic->dev_, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "microphone did not start");
        return false;
      }
      esp_codec_dev_set_in_gain(mic->dev_, mic->link_.gain_db);
      return true;
    }
    void power_down() { esp_codec_dev_close(mic->dev_); }
    void drain() {
      // The receive channel kept running for the speaker; skip its stale buffers.
      if (!mic->link_.rx) return;
      uint8_t scratch[512];
      size_t got = 0;
      for (int i = 0; i < 64; ++i)
        if (i2s_channel_read(mic->link_.rx, scratch, sizeof(scratch), &got, 0) != ESP_OK || !got) break;
    }
    bool read(int16_t* chunk) {
      void* data = mic->rmnm_ ? static_cast<void*>(mic->raw_) : static_cast<void*>(chunk);
      const size_t bytes = mic->rmnm_ ? kMicChunk * 4 * sizeof(int16_t) : kMicChunk * sizeof(int16_t);
      if (esp_codec_dev_read(mic->dev_, data, bytes) != ESP_CODEC_DEV_OK) return false;
      if (mic->rmnm_) hg::ws185_mono(mic->raw_, chunk, kMicChunk);
      return true;
    }
    void deliver(const int16_t* chunk) { events::post(EventType::Mic, chunk, kMicChunk * sizeof(int16_t)); }
    void wait() { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); }
    void pause() { vTaskDelay(pdMS_TO_TICKS(10)); }
  } ops{self};
  hg::MicPower power(self->link_.switchable);
  for (;;) power.turn(self->capturing_.load(), ops, pcm);
}

// --------------------------------------------------------------------------
// Speaker

bool CodecSpeaker::begin(esp_codec_dev_handle_t dev, bool stereo32, uint32_t sample_rate) {
  if (!dev) return false;
  rate_ = sample_rate ? sample_rate : CodecAudio::kRate;
  const auto* dac = codec_config(kDac);
  const bool shared_chip = shared_codec_chip(dac, codec_config(kAdc));
  uint8_t* storage = static_cast<uint8_t*>(heap_caps_malloc(kSpeakerBuffer + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  static StaticStreamBuffer_t control;
  if (storage) buffer_ = xStreamBufferCreateStatic(kSpeakerBuffer, 1, storage, &control);
  else buffer_ = xStreamBufferCreate(16 * 1024, 1);
  if (!buffer_) {
    free(storage);
    if (!shared_chip) esp_codec_dev_close(dev);
    return false;
  }
  dev_ = dev;
  capacity_ = storage ? kSpeakerBuffer : 16 * 1024;
  stereo32_ = stereo32;
#if CONFIG_HG_CODEC_DAC_FADE_RAMP
  es8311_fade_ramp_ = chip_is(dac, kEs8311);
#endif
#if CONFIG_HG_SPEAKER_PA_RUNTIME
  bmgr_set_speaker_pa(false);
  pa_.emplace([this](void* chunk, size_t bytes) { return xStreamBufferReceive(buffer_, chunk, bytes, 0); },
              [this] { xStreamBufferReset(buffer_); }, bmgr_set_speaker_pa);
#endif
  if (stereo32) {
    stereo_ = static_cast<int32_t*>(heap_caps_malloc(kSpeakerChunk * 2 * sizeof(int32_t), MALLOC_CAP_8BIT));
  }
  if ((!stereo32 || stereo_) && xTaskCreate(&CodecSpeaker::task, "hg-spk", 4096, this, 7, &task_) == pdPASS) {
#if !CONFIG_HG_SPEAKER_PA_RUNTIME
    // With playback gating disabled, enable any PA outside the codec driver.
    if (dac && dac->codec_pa_cfg.pa_pin < 0) bmgr_set_speaker_pa(true);
#endif
    return true;
  }
  vStreamBufferDelete(buffer_);
  free(storage);
  free(stereo_);
  buffer_ = nullptr;
  stereo_ = nullptr;
  pa_.reset();
  if (!shared_chip) esp_codec_dev_close(dev);
  dev_ = nullptr;
  capacity_ = 0;
  return false;
}

void CodecSpeaker::power_down() {
  if (!dev_ || !can_power_down_ || !powered_ || busy()) return;
  esp_codec_dev_close(dev_);
  powered_ = false;
}

void CodecSpeaker::power_up() {
  if (!dev_ || powered_) return;
  esp_codec_dev_sample_info_t fs = format_;
  if (esp_codec_dev_open(dev_, &fs) != ESP_CODEC_DEV_OK) {
    ESP_LOGW(TAG, "speaker did not start");
    return;
  }
  mute_speaker(dev_, volume_, es8311_fade_ramp_);
  powered_ = true;
}

bool CodecSpeaker::begin(uint32_t sample_rate) {
  if (!dev_) return false;
  if (sample_rate != rate_) {
    // The host resamples to the rate the device declares, so this is not expected.
    ESP_LOGW(TAG, "speaker runs at %u Hz only", static_cast<unsigned>(rate_));
    return false;
  }
  // A stream still open, draining, queued or being reset is aborted first. Without the PA
  // queue the speaker task empties the queue for that abort() on its next pass, and audio
  // written before then would go with the old: wait for that reset, at most 6 ticks, so
  // write() stays non-blocking. The P4 speaker waits in begin() too, and as there, an idle
  // speaker has nothing to drop and starts at once. The PA queue resets inside abort().
  if (pa_ || busy() || flush_) abort();
  for (int i = 0; !pa_ && flush_ && i < 6; ++i) vTaskDelay(1);
  if (!pa_ && flush_) return false;
  power_up();  // a reply can start before the doze that powered it down ends
  if (!powered_) return false;
  open_ = true;
  draining_ = false;
  return true;
}

void CodecSpeaker::write(const int16_t* samples, size_t count) {
  if (!open_) return;
  size_t bytes = count * sizeof(int16_t);
  // The app task is the only writer, so the room can only grow before the send.
  // Whole samples only: a partial one would shift every later sample by a byte.
  size_t fit = hg::whole_sample_bytes(bytes, xStreamBufferSpacesAvailable(buffer_));
  size_t sent = xStreamBufferSend(buffer_, samples, fit, 0);
  if (task_) xTaskNotifyGive(task_);  // an idle speaker task waits for this
  if (sent < bytes) {
    // Counted for the stream-end log; warn at most every 2 s.
    drop_bytes_ += bytes - sent;
    static int64_t last_drop_log = 0;
    int64_t now = esp_timer_get_time() / 1000;
    if (now - last_drop_log > 2000) {
      last_drop_log = now;
      ESP_LOGW(TAG, "playback buffer full, dropped %u B cumulative", static_cast<unsigned>(drop_bytes_.load()));
    }
  }
}

void CodecSpeaker::end() {
  // Publication order matters: mark draining first. A consumer that observes
  // open_ == false must already see draining_ == true, or it could mute the amp
  // with queued audio still unplayed.
  draining_ = true;
  open_ = false;
}

void CodecSpeaker::abort() {
  open_ = false;
  draining_ = false;
  if (pa_) pa_->abort();
  flush_ = true;
  if (task_) xTaskNotifyGive(task_);
}

bool CodecSpeaker::busy() const {
  return open_ || draining_ || (buffer_ && xStreamBufferBytesAvailable(buffer_) > 0);
}

void CodecSpeaker::set_volume(uint8_t percent) {
  volume_ = percent > 100 ? 100 : percent;
  if (dev_ && powered_) esp_codec_dev_set_out_vol(dev_, volume_);
}

void CodecSpeaker::task(void* arg) {
  auto* self = static_cast<CodecSpeaker*>(arg);
  int16_t chunk[kSpeakerChunk];
  int32_t* stereo = self->stereo_;
  auto& pa = self->pa_;
  bool playing = false;
  int64_t stream_t0 = 0;
  uint64_t stream_bytes = 0;
  hg::SpeakerUnderruns gaps;
  for (;;) {
    if (self->flush_) {
      stream_t0 = 0;
      stream_bytes = 0;
      self->drop_bytes_ = 0;
      gaps.finish();  // an aborted stream isn't reported
      if (pa) {
        // abort() already emptied the queue and turned the amplifier off.
        esp_codec_dev_set_out_mute(self->dev_, true);
        playing = false;
      } else {
        xStreamBufferReset(self->buffer_);
      }
      self->flush_ = false;  // only after the reset: a write() waiting for it is not wiped
    }
    uint32_t generation = 0;
    size_t got = pa ? pa->receive(chunk, sizeof(chunk), generation)
                    : xStreamBufferReceive(self->buffer_, chunk, sizeof(chunk), pdMS_TO_TICKS(20));
    // Received while an abort() waits for its reset: audio from before it. Drop it;
    // the reset comes next. (The PA queue drops such a chunk by its generation.)
    if (!pa && self->flush_) continue;
    if (got == 0) {
      if (playing && self->open_) gaps.ran_dry(speaker_now_ms());
      if (playing && !self->open_) {
        // The ring is empty but the last real audio may still sit in the I2S DMA
        // ring (esp_codec_dev_write/i2s_channel_write return once queued, not once
        // played). Push silence exceeding DMA ring depth before muting, else the
        // final phoneme clips. I2S_CHANNEL_DEFAULT_CONFIG gives 6 DMA descriptors
        // x 240 frames, in the codec's actual frame width: mono 16-bit = 2880 B
        // (60 ms at 24 kHz); stereo 32-bit = 11520 B. Silence is written in that
        // same width, sized to exceed the ring with margin (3 x 1 KB for mono16,
        // 3 x 4 KB through the stereo conversion for stereo32).
        int errs = 0, first_rc = 0;
        if (self->stereo32_) {
          // Convert silence through the same width path as real audio: 1KB of
          // int16 mono becomes 4KB of int32 stereo; 3 writes = 12288 B > 11520 B.
          for (int i = 0; i < 3 && !self->flush_; i++) {  // a new stream waits: stop early
            memset(self->stereo_, 0, kSpeakerChunk * 2 * sizeof(int32_t));
            int rc = esp_codec_dev_write(self->dev_, self->stereo_, kSpeakerChunk * 2 * sizeof(int32_t));
            if (rc != ESP_CODEC_DEV_OK) { errs++; if (!first_rc) first_rc = rc; }
          }
        } else {
          memset(chunk, 0, sizeof(chunk));  // got == 0, so nothing in it is unplayed
          for (int i = 0; i < 3 && !self->flush_; i++) {  // a new stream waits: stop early
            int rc = esp_codec_dev_write(self->dev_, chunk, sizeof(chunk));
            if (rc != ESP_CODEC_DEV_OK) { errs++; if (!first_rc) first_rc = rc; }
          }
        }
        esp_codec_dev_set_out_mute(self->dev_, true);
        if (pa) vTaskDelay(pdMS_TO_TICKS(20));  // DAC decays to silence before PA off
        self->draining_ = false;  // busy() stays true until the tail is played and muted
        if (errs) ESP_LOGW(TAG, "spk tail drain: %d/3 writes failed (rc of first=%d), tail may clip", errs, first_rc);
        if (pa) pa->disable();
        // One line per finished stream: underruns (speaker_underruns.hpp), then
        // what played and what overflowed. ~1.00x means it played in real time.
        const auto t = gaps.finish();
        const int64_t elapsed = stream_t0 ? esp_timer_get_time() / 1000 - stream_t0 : 0;
        ESP_LOGI(TAG, "playback ended: %u underruns, %u ms in total, longest %u ms; %llu B played, %u B dropped, "
                 "in %lld ms (%.2fx real time)",
                 static_cast<unsigned>(t.count), static_cast<unsigned>(t.total_ms), static_cast<unsigned>(t.longest_ms),
                 static_cast<unsigned long long>(stream_bytes), static_cast<unsigned>(self->drop_bytes_.exchange(0)),
                 static_cast<long long>(elapsed),
                 elapsed > 0 ? static_cast<double>(stream_bytes) / elapsed /
                     (self->rate_ * sizeof(int16_t) / 1000.0) : 0.0);
        stream_t0 = 0;
        stream_bytes = 0;
        playing = false;
      } else if (!self->open_ && self->draining_) {
        // Closed with nothing played (its audio was dropped, or none came): nothing
        // is left to drain, so busy() must not stay true until the next stream.
        self->draining_ = false;
      }
      // Idle on a light-sleep board: wait for write()/abort() instead of waking
      // every 20 ms, so a doze can light-sleep. Draining, and other boards, keep
      // the short poll.
      if (pa) {
        if (self->can_power_down_ && !playing) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        else vTaskDelay(pdMS_TO_TICKS(20));
      }
      continue;
    }
    gaps.resumed(speaker_now_ms());
    if (!playing) {
      if (pa) {
        if (!pa->enable(generation)) continue;
        vTaskDelay(pdMS_TO_TICKS(20));  // PA settles while the DAC is still muted
      }
      esp_codec_dev_set_out_mute(self->dev_, false);
      playing = true;
    } else if (pa && !pa->enable(generation)) {
      continue;  // a chunk taken before an abort(): drop it rather than play it
    }
    if (stream_t0 == 0) stream_t0 = esp_timer_get_time() / 1000;  // the stream-end log's clock starts at the first frame played
    if (self->stereo32_) {
      const size_t frames = got / sizeof(int16_t);
      hg::ws185_stereo32(chunk, stereo, frames);
      esp_codec_dev_write(self->dev_, stereo, static_cast<int>(frames * 2 * sizeof(int32_t)));
      stream_bytes += frames * sizeof(int16_t);  // the stream's own bytes, not the 4x wider I2S frames
    } else {
      size_t wr = got & ~static_cast<size_t>(1);
      esp_codec_dev_write(self->dev_, chunk, static_cast<int>(wr));
      stream_bytes += wr;
    }
  }
}

}  // namespace hgp
