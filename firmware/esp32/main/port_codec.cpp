// The shared I2C bus, and audio through codec chips: an ES8311, ES8388 or ES8389 DAC,
// an AW88298 speaker amplifier, and an ES7210 ADC for the microphones, on one
// duplex I2S bus (esp_codec_dev does the codec register work).
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <cstring>

#include "esp_codec_dev_defaults.h"
#include "es7243_adc.h"
#include "es7243e_adc.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "mic_power.hpp"
#include "speaker_queue.hpp"
#include "ws185.hpp"

namespace hgp {
namespace {

const char* TAG = "hg.codec";
constexpr size_t kMicChunk = 320; // 6.7 ms at 48 kHz
constexpr size_t kSpeakerBuffer = 192 * 1024;  // absorbs WiFi-burst backlog without dropping; PSRAM, 8 MB free
constexpr size_t kSpeakerChunk = 512;         // samples per codec write

// esp_codec_dev 1.5.11's ES8389 mute sets the ADC's mute bits (register 0x20), which
// silences the microphone and leaves the speaker playing. The DAC's are in 0x40.
void set_dac_mute(esp_codec_dev_handle_t dev, bool es8389, bool mute) {
  if (!es8389) {
    esp_codec_dev_set_out_mute(dev, mute);
    return;
  }
  int value = 0;
  if (esp_codec_dev_read_reg(dev, 0x40, &value) != ESP_CODEC_DEV_OK) return;
  esp_codec_dev_write_reg(dev, 0x40, (value & ~0x03) | (mute ? 0x03 : 0));
}

}  // namespace

// --------------------------------------------------------------------------
// I2C

namespace i2c {
namespace {
i2c_master_bus_handle_t open(const I2cBusConfig& cfg, i2c_port_num_t port, i2c_master_bus_handle_t& handle) {
  if (handle || cfg.sda < 0 || cfg.scl < 0) return handle;
  i2c_master_bus_config_t bus_cfg = {};
  bus_cfg.i2c_port = port;
  bus_cfg.sda_io_num = static_cast<gpio_num_t>(cfg.sda);
  bus_cfg.scl_io_num = static_cast<gpio_num_t>(cfg.scl);
  bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
  bus_cfg.glitch_ignore_cnt = 7;
  bus_cfg.flags.enable_internal_pullup = true;
  if (i2c_new_master_bus(&bus_cfg, &handle) != ESP_OK) {
    ESP_LOGE(TAG, "I2C bus on SDA %d / SCL %d failed", cfg.sda, cfg.scl);
    handle = nullptr;
  }
  return handle;
}
}  // namespace

i2c_master_bus_handle_t bus(const I2cBusConfig& cfg) {
  static i2c_master_bus_handle_t handle = nullptr;
  return open(cfg, I2C_NUM_0, handle);
}

i2c_master_bus_handle_t touch_bus(const I2cBusConfig& cfg) {
#if SOC_I2C_NUM > 1
  static i2c_master_bus_handle_t handle = nullptr;
  return open(cfg, I2C_NUM_1, handle);
#else
  // One I2C controller (the ESP32-C3): a touch controller wired apart has no
  // second bus to live on, and no such board exists for this chip.
  (void)cfg;
  return nullptr;
#endif
}
}  // namespace i2c

// --------------------------------------------------------------------------
// Codecs

bool CodecAudio::begin(const CodecAudioConfig& cfg, i2c_master_bus_handle_t bus) {
  if (!bus) return false;
  if (cfg.speaker_pa && cfg.pa >= 0) {
    gpio_reset_pin(static_cast<gpio_num_t>(cfg.pa));
    gpio_set_direction(static_cast<gpio_num_t>(cfg.pa), GPIO_MODE_OUTPUT);
    gpio_set_level(static_cast<gpio_num_t>(cfg.pa), 0);
  }
  // Port 1 leaves port 0 to the speaker/mic paths on chips with two controllers.
  // A single-controller chip (the ESP32-C3) has no port 1 at all, so asking for it
  // only logs `invalid I2S port id`; pick the port at build time there and keep the
  // runtime fallback for the two-controller parts.
#if SOC_I2S_NUM > 1
  int port = I2S_NUM_1;
#else
  int port = I2S_NUM_0;
#endif
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(port, I2S_ROLE_MASTER);
  chan.auto_clear = true;  // silence on underrun instead of repeating the last buffer
  esp_err_t opened = i2s_new_channel(&chan, &tx_, &rx_);
#if SOC_I2S_NUM > 1
  if (opened != ESP_OK) {
    port = I2S_NUM_0;
    chan = I2S_CHANNEL_DEFAULT_CONFIG(port, I2S_ROLE_MASTER);
    chan.auto_clear = true;
    opened = i2s_new_channel(&chan, &tx_, &rx_);
  }
#endif
  if (opened != ESP_OK) {
    ESP_LOGE(TAG, "no I2S controller took a duplex channel");
    return false;
  }
  i2s_std_config_t std_cfg = {};
  std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(cfg.sample_rate);  // MCLK = 256 x fs
  // The classic-ESP32 macro compares its arguments without parenthesizing them,
  // so a ternary passed straight in would bind wrong; name them first.
  const auto bits = cfg.stereo32 ? I2S_DATA_BIT_WIDTH_32BIT : I2S_DATA_BIT_WIDTH_16BIT;
  const auto slots = cfg.stereo32 ? I2S_SLOT_MODE_STEREO : I2S_SLOT_MODE_MONO;
  std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(bits, slots);
  std_cfg.gpio_cfg.mclk = static_cast<gpio_num_t>(cfg.mclk);
  std_cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(cfg.bclk);
  std_cfg.gpio_cfg.ws = static_cast<gpio_num_t>(cfg.ws);
  std_cfg.gpio_cfg.dout = static_cast<gpio_num_t>(cfg.dout);
  std_cfg.gpio_cfg.din = static_cast<gpio_num_t>(cfg.din);
  if (i2s_channel_init_std_mode(tx_, &std_cfg) != ESP_OK || i2s_channel_init_std_mode(rx_, &std_cfg) != ESP_OK) {
    ESP_LOGE(TAG, "I2S setup failed");
    return false;
  }
  i2s_channel_enable(tx_);
  i2s_channel_enable(rx_);

  audio_codec_i2s_cfg_t i2s_cfg = {};
  i2s_cfg.port = port;
  i2s_cfg.rx_handle = rx_;
  i2s_cfg.tx_handle = tx_;
  const audio_codec_data_if_t* data_if = audio_codec_new_i2s_data(&i2s_cfg);
  const audio_codec_gpio_if_t* gpio_if = audio_codec_new_gpio();

  audio_codec_i2c_cfg_t dac_i2c = {};
  dac_i2c.port = I2C_NUM_0;
  // Address macros are the 8-bit form. The I2C driver shifts them to 7-bit.
  dac_i2c.addr = cfg.dac_addr                         ? static_cast<uint8_t>(cfg.dac_addr << 1)
               : cfg.speaker == SpeakerCodec::Aw88298 ? AW88298_CODEC_DEFAULT_ADDR
               : cfg.speaker == SpeakerCodec::Es8388  ? ES8388_CODEC_DEFAULT_ADDR
               : cfg.speaker == SpeakerCodec::Es8389  ? ES8389_CODEC_DEFAULT_ADDR
                                                      : ES8311_CODEC_DEFAULT_ADDR;
  dac_i2c.bus_handle = bus;
  es8311_codec_cfg_t dac = {};
  dac.ctrl_if = audio_codec_new_i2c_ctrl(&dac_i2c);
  dac.gpio_if = gpio_if;
  // The ES8311 and ES8389 have an ADC too. A board that wires an analog microphone to the
  // speaker codec uses one codec handle for both directions instead of an ES7210.
  const bool shared = (cfg.mic == MicCodec::Es8311 && cfg.speaker == SpeakerCodec::Es8311) ||
                      (cfg.mic == MicCodec::Es8389 && cfg.speaker == SpeakerCodec::Es8389);
  dac.codec_mode = shared ? ESP_CODEC_DEV_WORK_MODE_BOTH : ESP_CODEC_DEV_WORK_MODE_DAC;
  // With pa_pin, esp_codec_dev turns the amplifier on in esp_codec_dev_open()
  // and leaves it on; muting only writes a DAC register. speaker_pa boards
  // keep it off while idle and drop it as soon as playback is aborted.
  dac.pa_pin = cfg.speaker_pa ? -1 : static_cast<int16_t>(cfg.pa);
  dac.pa_reverted = false;
  dac.master_mode = false;
  dac.use_mclk = cfg.dac_mclk;
  // A shared handle records too. Without this the driver puts the ADC in the left I2S
  // slot and a copy of the DAC's output in the right (register 0x44, 0x58), an echo
  // reference nothing here reads; with it both slots carry the microphone (0x08).
  dac.no_dac_ref = shared;
  dac.hw_gain.pa_voltage = cfg.amp_supply_v;
  dac.hw_gain.codec_dac_voltage = 3.3;
  esp_codec_dev_cfg_t out_cfg = {};
  out_cfg.dev_type = shared ? ESP_CODEC_DEV_TYPE_IN_OUT : ESP_CODEC_DEV_TYPE_OUT;
  if (cfg.speaker == SpeakerCodec::Aw88298) {
    aw88298_codec_cfg_t amp = {};
    amp.ctrl_if = dac.ctrl_if;
    amp.gpio_if = gpio_if;
    // No reserve: the driver subtracts the hardware gain from every volume, and 15 dB here (about
    // 11.4 dB net, with the 3.3 V/5 V default) held 100% near -11 dB. M5Unified runs this
    // amplifier at 0 dB (HAGCCFG4 0x0064) on the CoreS3. The driver leaves the AW88298's AGC off
    // (HAGCE=0), so nothing limits the level beyond the volume itself. Checked by ear on a
    // CoreS3, with no audible distortion at 100 (issue #289).
    amp.hw_gain.pa_gain = 0;
    out_cfg.codec_if = aw88298_codec_new(&amp);
  } else if (cfg.speaker == SpeakerCodec::Es8388) {
    // DAC only. The ES8388 ADC is not the microphone path.
    es8388_codec_cfg_t es8388 = {};
    es8388.ctrl_if = dac.ctrl_if;
    es8388.gpio_if = gpio_if;
    es8388.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    es8388.pa_pin = cfg.speaker_pa ? -1 : static_cast<int16_t>(cfg.pa);
    es8388.pa_reverted = false;
    es8388.master_mode = false;
    es8388.hw_gain.pa_voltage = cfg.amp_supply_v;
    es8388.hw_gain.codec_dac_voltage = 3.3;
    out_cfg.codec_if = es8388_codec_new(&es8388);
  } else if (cfg.speaker == SpeakerCodec::Es8389) {
    // no_dac_ref stays false although nothing reads the reference (the DAC's output in the
    // right slot; the microphone is the left one): it also picks the driver's clock settings.
    // With it true they are the 32 x fs row, which on the Waveshare S31 filled the microphone,
    // the speaker or both with noise on most starts. The 64 x fs row was clean on all of 14.
    es8389_codec_cfg_t es8389 = {};
    es8389.ctrl_if = dac.ctrl_if;
    es8389.gpio_if = gpio_if;
    es8389.codec_mode = shared ? ESP_CODEC_DEV_WORK_MODE_BOTH : ESP_CODEC_DEV_WORK_MODE_DAC;
    es8389.pa_pin = cfg.speaker_pa ? -1 : static_cast<int16_t>(cfg.pa);
    es8389.pa_reverted = false;
    es8389.master_mode = false;
    es8389.use_mclk = cfg.dac_mclk;
    es8389.no_dac_ref = false;
    es8389.hw_gain.pa_voltage = cfg.amp_supply_v;
    es8389.hw_gain.codec_dac_voltage = 3.3;
    es8389.hw_gain.pa_gain = cfg.amp_reserve_db;
    out_cfg.codec_if = es8389_codec_new(&es8389);
  } else {
    out_cfg.codec_if = es8311_codec_new(&dac);
  }
  out_cfg.data_if = data_if;
  out_ = out_cfg.codec_if ? esp_codec_dev_new(&out_cfg) : nullptr;

  if (!shared) {
    audio_codec_i2c_cfg_t adc_i2c = {};
    adc_i2c.port = I2C_NUM_0;
    // Seeed's Watcher BSP probes the older ES7243 at 0x13 before its ES7243E: units carry either.
    constexpr uint8_t kEs7243Addr = 0x13;
    es7243_fitted_ = cfg.mic == MicCodec::Es7243e && i2c_master_probe(bus, cfg.mic_addr, 50) != ESP_OK &&
                     i2c_master_probe(bus, kEs7243Addr, 50) == ESP_OK;
    // The ES7210's 7-bit address is strapped by AD1/AD0 over 0x40-0x43. The schematic
    // says 0x40, but shipped 1.75C units answer at 0x41, so use the first that ACKs.
    constexpr uint8_t kEs7210FirstAddr = 0x40;
    const uint8_t es7210_last = cfg.es7210_probe_last;
    uint8_t es7210_addr = kEs7210FirstAddr;
    if (cfg.mic == MicCodec::Es7210) {
      while (es7210_addr <= es7210_last && i2c_master_probe(bus, es7210_addr, 50) != ESP_OK) ++es7210_addr;
      if (es7210_addr > es7210_last) {
        es7210_addr = kEs7210FirstAddr;  // none answered; opening 0x40 logs the driver's failure
        ESP_LOGW(TAG, "es7210: no device at 0x40-0x%02x", es7210_last);
      } else if (es7210_addr != kEs7210FirstAddr) {
        ESP_LOGI(TAG, "es7210 at 0x%02x, not 0x40: an address pin reads high", es7210_addr);
      }
    }
    // esp_codec_dev takes the 8-bit address form; mic_addr is the 7-bit one.
    adc_i2c.addr = cfg.mic != MicCodec::Es7243e ? static_cast<uint8_t>(es7210_addr << 1)
                 : static_cast<uint8_t>((es7243_fitted_ ? kEs7243Addr : cfg.mic_addr) << 1);
    adc_i2c.bus_handle = bus;
    esp_codec_dev_cfg_t in_cfg = {};
    in_cfg.dev_type = ESP_CODEC_DEV_TYPE_IN;
    if (es7243_fitted_) {
      es7243_codec_cfg_t adc = {};
      adc.ctrl_if = audio_codec_new_i2c_ctrl(&adc_i2c);
      in_cfg.codec_if = es7243_codec_new(&adc);
    } else if (cfg.mic == MicCodec::Es7243e) {
      es7243e_codec_cfg_t adc = {};
      adc.ctrl_if = audio_codec_new_i2c_ctrl(&adc_i2c);
      in_cfg.codec_if = es7243e_codec_new(&adc);
    } else {
      es7210_codec_cfg_t adc = {};
      adc.ctrl_if = audio_codec_new_i2c_ctrl(&adc_i2c);
      adc.mic_selected = cfg.es7210_mics;
      in_cfg.codec_if = es7210_codec_new(&adc);
    }
    in_cfg.data_if = data_if;
    in_ = in_cfg.codec_if ? esp_codec_dev_new(&in_cfg) : nullptr;
  }

  // Both stay open at one rate: they share the I2S clocks.
  esp_codec_dev_sample_info_t fs = {};
  fs.sample_rate = cfg.sample_rate;
  fs.channel = cfg.stereo32 ? 2 : 1;
  fs.bits_per_sample = cfg.stereo32 ? 32 : 16;
  // esp_codec_dev turns a 1-channel open into "2 channels, keep channel 0" and sets the
  // I2S slot mask from that, so the right slot has to be asked for the same way: two
  // channels, keep channel 1. The I2S channel then reads mono samples from the right slot.
  esp_codec_dev_sample_info_t in_fs = fs;
  if (cfg.mic_right_slot && !cfg.stereo32) {
    in_fs.channel = 2;
    in_fs.channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
  }
  if (out_ && esp_codec_dev_open(out_, &fs) != ESP_CODEC_DEV_OK) out_ = nullptr;
  if (shared) in_ = out_;  // one handle, opened once
  else if (in_ && esp_codec_dev_open(in_, &in_fs) != ESP_CODEC_DEV_OK) in_ = nullptr;
  if (out_) {
    esp_codec_dev_set_out_vol(out_, 70);
    set_dac_mute(out_, cfg.speaker == SpeakerCodec::Es8389, true);  // unmuted while something plays
    // A board that asks for it: the ES8311's DAC ramps volume on mute/unmute (reg 0x37, ramp
    // rate in bits 4-7). Another speaker codec has some other register there.
    if (cfg.dac_fade_ramp && cfg.speaker == SpeakerCodec::Es8311) esp_codec_dev_write_reg(out_, 0x37, 0x38);
  }
  if (in_) esp_codec_dev_set_in_gain(in_, cfg.mic_gain_db);
  mic_link_ = {in_ && in_ != out_, rx_, shared ? fs : in_fs, cfg.mic_gain_db};
  out_format_ = fs;
  mic_name_ = shared                         ? (cfg.speaker == SpeakerCodec::Es8389 ? "es8389" : "es8311")
              : es7243_fitted_               ? "es7243"
              : cfg.mic == MicCodec::Es7243e ? "es7243e"
                                             : "es7210";
  ESP_LOGI(TAG, "codecs: speaker %s, microphones %s (%s%s), %u Hz", out_ ? "ready" : "missing", in_ ? "ready" : "missing",
           mic_name_, shared ? " analog" : "", static_cast<unsigned>(cfg.sample_rate));
  return out_ || in_;
}

// --------------------------------------------------------------------------
// Microphone

bool CodecMic::begin(esp_codec_dev_handle_t dev, const CodecAudioConfig& cfg, const CodecAudio::MicLink& link) {
  if (!dev) return false;
  dev_ = dev;
  link_ = link;
  const bool rmnm = cfg.rmnm_mics;
  rmnm_ = rmnm;
  rmnm_slot_ = (cfg.rmnm_slot == 1 || cfg.rmnm_slot == 3) ? cfg.rmnm_slot : 0;
  eq_.set(cfg.mic_eq, cfg.mic_eq_stages);
  if (rmnm) {
    raw_ = static_cast<int16_t*>(heap_caps_malloc(kMicChunk * 4 * sizeof(int16_t), MALLOC_CAP_8BIT));
    if (!raw_) return false;
  }
  xTaskCreate(&CodecMic::task, "hg-mic", 4096, this, 6, &task_);
  return true;
}

bool CodecMic::start(uint32_t sample_rate) {
  if (!dev_) return false;
  if (sample_rate != link_.format.sample_rate) {
    ESP_LOGW(TAG, "microphone runs at %u Hz only", static_cast<unsigned>(link_.format.sample_rate));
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
      mic->eq_.reset();  // no filter memory from the previous recording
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
      if (mic->rmnm_) {
        if (mic->rmnm_slot_) hg::rmnm_slot_mono(mic->raw_, chunk, kMicChunk, mic->rmnm_slot_);
        else hg::ws185_mono(mic->raw_, chunk, kMicChunk);
      }
      mic->eq_.process(chunk, kMicChunk);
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

bool CodecSpeaker::begin(esp_codec_dev_handle_t dev, bool stereo32, int pa, uint32_t sample_rate) {
  if (!dev) return false;
  dev_ = dev;
  uint8_t* storage = static_cast<uint8_t*>(heap_caps_malloc(kSpeakerBuffer + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  static StaticStreamBuffer_t control;
  if (storage) buffer_ = xStreamBufferCreateStatic(kSpeakerBuffer, 1, storage, &control);
  else buffer_ = xStreamBufferCreate(16 * 1024, 1);
  if (!buffer_) return false;
  capacity_ = storage ? kSpeakerBuffer : 16 * 1024;
  stereo32_ = stereo32;
  rate_ = sample_rate;
  if (pa >= 0) {
    const auto pin = static_cast<gpio_num_t>(pa);
    pa_.emplace([this](void* chunk, size_t bytes) { return xStreamBufferReceive(buffer_, chunk, bytes, 0); },
                [this] { xStreamBufferReset(buffer_); },
                [pin](bool on) { gpio_set_level(pin, on); });
  } else if (board_pa) {
    pa_.emplace([this](void* chunk, size_t bytes) { return xStreamBufferReceive(buffer_, chunk, bytes, 0); },
                [this] { xStreamBufferReset(buffer_); }, board_pa);
  }
  if (stereo32) {
    stereo_ = static_cast<int32_t*>(heap_caps_malloc(kSpeakerChunk * 2 * sizeof(int32_t), MALLOC_CAP_8BIT));
    if (!stereo_) return false;
  }
  xTaskCreate(&CodecSpeaker::task, "hg-spk", 4096, this, 7, &task_);
  return true;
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
  esp_codec_dev_set_out_vol(dev_, volume_);
  set_dac_mute(dev_, es8389, true);  // unmuted while something plays
  if (es8311_fade_ramp) esp_codec_dev_write_reg(dev_, 0x37, 0x38);  // reopening reset it (CodecAudio::begin)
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
  power_up();  // a reply can start before the doze that powered it down ends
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
        set_dac_mute(self->dev_, self->es8389, true);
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
        // (30 ms at 48 kHz); stereo 32-bit = 11520 B. Silence is written in that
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
        set_dac_mute(self->dev_, self->es8389, true);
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
      set_dac_mute(self->dev_, self->es8389, false);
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
