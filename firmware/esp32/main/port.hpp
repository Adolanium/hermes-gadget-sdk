// ESP32 implementations of the core HAL, plus the event queue that moves
// driver events (Wi-Fi, WebSocket, microphone, console) onto the app task.
//
// Threading rule: hg::App is only touched by the app task (app_main's loop).
// Driver tasks and callbacks post Events; the loop dispatches them.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/time.h>
#include <utility>
#include <vector>

#include "freertos/FreeRTOS.h"  // must precede every other FreeRTOS header

#include "board.hpp"
#if __has_include("gen_board_device_custom.h")
#include "gen_board_device_custom.h"
#endif
#include "axp2101.hpp"
#include "band_flush.hpp"
#include "bmi270.hpp"
#include "cores3.hpp"
#include "pcf85063.hpp"
#include "rx8130.hpp"
#include "qmi8658.hpp"
#include "shared_reply.hpp"
#include "sticks3.hpp"
#include "stopwatch.hpp"
#include "speaker_pa.hpp"
#include "speaker_underruns.hpp"
#include "tag_scanner.hpp"
#include "tailnet_watch.hpp"
#include "wifi_fast.hpp"
#include "wifi_pick.hpp"
#include "wifi_power.hpp"
#include "wifi_retry.hpp"
#include "ws_link.hpp"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_lcd_panel_io.h"
#include "soc/soc_caps.h"
// The RGB panel header only exists for chips with an LCD_CAM RGB scanout
// (ESP32-S3/P4); a classic ESP32 build has neither it nor RgbDisplay.
#if SOC_LCD_RGB_SUPPORTED
#include "esp_lcd_panel_rgb.h"
#endif
#if SOC_MIPI_DSI_SUPPORTED
#include "esp_lcd_mipi_dsi.h"
#include "stc8_battery.hpp"
#endif
#include "esp_lcd_io_i80.h"
#include "esp_lcd_types.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_websocket_client.h"
#include "esp_http_server.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "hg/app.hpp"
#include "hg/hal.hpp"
#include "hg/setup.hpp"
#include "hg/wifi_networks.hpp"

struct OpusDecoder;  // libopus (opus.h); only port_opus.cpp includes it

namespace hgp {

// ---------------------------------------------------------------------------
// Events

enum class EventType : uint8_t { NetUp, NetDown, WsOpen, WsText, WsBinary, WsClosed, Mic, Console, Touch,
                                 WifiStarted, WifiDisconnected, WifiProvision, WifiScanDone, Phone, TimeSynced };

// Payload of Phone events (posted by the Bluetooth host task).
struct PhoneSample {
  enum class Kind : uint8_t { Passkey, Paired, Failed, Status };
  Kind kind;
  uint32_t passkey;  // Passkey: the code to show
  uint8_t paired;    // Status: phones paired
  bool connected;    // Status: one is connected now
};

// Payloads of Touch, Key and Encoder events (posted by the input task).
struct TouchSample {
  bool touching;
  int16_t x, y;
};

// Wakes a console command when the app task has answered it.
struct ConsoleSignal {
  SemaphoreHandle_t handle = xSemaphoreCreateBinary();
  ~ConsoleSignal() {
    if (handle) vSemaphoreDelete(handle);
  }
  void give() {
    if (handle) xSemaphoreGive(handle);
  }
  bool wait(uint32_t timeout_ms) { return handle && xSemaphoreTake(handle, pdMS_TO_TICKS(timeout_ms)) == pdTRUE; }
};

// Shared by the console task and the app task; see shared_reply.hpp.
using ConsoleRequest = hg::SharedReply<ConsoleSignal>;

struct Event {
  EventType type;
  uint32_t generation;  // WebSocket connection generation (stale events are dropped)
  uint8_t* data;        // heap payload owned by the event, freed after dispatch
  size_t len;
  ConsoleRequest* console;
};

namespace events {
void init();
// Copies `data`. Returns false (and drops the event) when the queue is full.
bool post(EventType type, const void* data = nullptr, size_t len = 0, uint32_t generation = 0,
          ConsoleRequest* console = nullptr);
bool receive(Event& out, TickType_t wait);
void release(Event& ev);
// {waiting, peak, depth, dropped} for `diag`: a full queue drops touches, keys and audio.
hg::json::Value stats();
}  // namespace events

// ---------------------------------------------------------------------------
// HAL implementations

// Local time from the system clock; false before a real date is set (RTC or
// network). Shared by EspSystem::wall_time and the diag report.
bool local_wall_time(hg::WallTime& out);

class EspSystem final : public hg::System {
 public:
  uint32_t now_ms() override;
  uint64_t now_us() override;
  void random_bytes(uint8_t* out, size_t len) override;
  void log(hg::LogLevel level, std::string_view message) override;
  bool wall_time(hg::WallTime& out) override;
  // With CONFIG_HG_LIGHT_SLEEP, keeps the chip out of light sleep
  // except while dozing. Call before power management enables light sleep.
  bool enable_doze();
  void set_dozing(bool dozing) override;
  static bool dozing_now();  // for tasks that poll: poll less while dozing
  // A lock holds the chip out of light sleep even while dozing (a Wi-Fi join attempt).
  // A task that relies on light-sleep wakes then keeps its awake path instead.
  static void set_sleep_held(bool held);
  static bool sleep_held_now();
  static inline void (*on_sleep_held_change)() = nullptr;  // e.g. end the touch task's wait
  std::function<void()> on_doze_start;  // e.g. power the speaker down
  std::function<void()> on_doze_end;    // e.g. power it up, retry Wi-Fi now: the user is back

 private:
  esp_pm_lock_handle_t awake_ = nullptr;  // held whenever not dozing
  bool dozing_ = false;
  int64_t doze_started_us_ = 0;
};

class NvsStorage final : public hg::Storage {
 public:
  bool begin();
  std::optional<std::string> get(std::string_view key) override;
  bool set(std::string_view key, std::string_view value) override;
  void erase(std::string_view key) override;

 private:
  uint32_t handle_ = 0;  // nvs_handle_t
  SemaphoreHandle_t lock_ = nullptr;  // the Wi-Fi task reads credentials too
};

class WsTransport final : public hg::Transport {
 public:
  void connect(const std::string& url, const std::string& subprotocol) override;
  bool send_text(std::string_view text) override;
  bool send_binary(const uint8_t* data, size_t len) override;
  void close() override;
  uint32_t generation() const { return gens_.current(); }
  // True once if the current connection was lost. Backs up the WsClosed event,
  // which the client may post from the app task itself while the queue is full.
  bool take_lost() { return gens_.take_lost(); }
  // True when the send task has been stuck on one item for hg::ws::kStuckMs, or
  // couldn't take a client to close: the transport can't recover without a restart.
  bool stuck() const;
  // While on (a turn), the send task logs once a second what it sent: bytes, messages, the
  // longest send, the queue's peak, refusals, the CPU clock and the signal ("uplink: ...").
  void set_metering(bool on) { metering_ = on; }

 private:
  static void on_event(void* arg, const char* base, int32_t id, void* data);
  // Sends run on their own task, so a slow or dead link never stalls the app
  // task (and with it the screen): send_*() only queue a copy.
  static void tx_task(void* arg);
  bool enqueue(uint8_t opcode, const void* data, size_t len);
  esp_websocket_client_handle_t client_ = nullptr;
  QueueHandle_t tx_ = nullptr;
  hg::ws::Generations gens_;
  hg::ws::TxWatch watch_;
  std::atomic<bool> handoff_failed_{false};
  std::string url_, subprotocol_;
  // Fragment reassembly, WebSocket task only: an old client's task can still be
  // delivering a frame after close(), so connect() leaves this alone. Each
  // message's first frame clears it.
  std::string rx_;
  uint8_t rx_opcode_ = 0;
  std::atomic<bool> metering_{false};
  std::atomic<uint32_t> refused_{0};  // messages enqueue() turned away for want of room
  // The send in flight on the send task (generation 0: none), for the close reason on_event
  // reports: a failed send closes the connection before it returns.
  std::atomic<uint32_t> sending_gen_{0}, sending_since_{0};
  std::atomic<uint32_t> connected_gen_{0};  // the last client generation that reached CONNECTED
  std::atomic<size_t> sending_bytes_{0};
};

// I2S MEMS microphone: a reader task posts 20 ms PCM16 chunks while capturing.
class I2sMic final : public hg::AudioIn {
 public:
  bool init();
  const char* name() const { return pdm_ ? "pdm" : "i2s"; }
  bool start(uint32_t sample_rate) override;
  void stop() override;

 private:
  static void task(void* arg);
  i2s_chan_handle_t rx_ = nullptr;
  i2s_chan_handle_t clock_tx_ = nullptr;
  uint32_t rate_ = 16000;
  bool pdm_ = false, wide_ = false;
  int sample_shift_ = 0, pdm_gain_ = 1;
  std::atomic<bool> capturing_{false};
};

// I2S amplifier fed from a stream buffer by a writer task.
// Speaker tasks time their underruns (speaker_underruns.hpp) with this clock and log
// them in one line when a stream has finished playing (port_audio.cpp).
uint32_t speaker_now_ms();
void log_underruns(const char* tag, const hg::SpeakerUnderruns::Totals& t);

bool dac_beep();

class I2sSpeaker final : public hg::AudioOut {
 public:
  bool init();
  bool begin(uint32_t sample_rate) override;
  void write(const int16_t* samples, size_t count) override;
  void end() override;
  void abort() override;
  bool busy() const override;
  void set_volume(uint8_t percent) override { volume_ = percent; }
  size_t buffer_bytes() const override { return capacity_; }

 private:
  static void task(void* arg);
  i2s_chan_handle_t tx_ = nullptr;
  i2s_std_clk_config_t clock_ = {};
  bool stereo_ = false, pa_runtime_ = false;
  StreamBufferHandle_t buffer_ = nullptr;
  size_t capacity_ = 0;
  std::atomic<uint32_t> rate_{16000};
  std::atomic<bool> open_{false};
  std::atomic<bool> draining_{false};
  std::atomic<bool> flush_{false};
  std::atomic<uint8_t> volume_{70};
};

// The GPIO interrupt service, installed once for every driver that adds a pin handler: a second
// install is refused with an error line.
inline bool gpio_isr_service() {
  static std::once_flag once;
  static esp_err_t err = ESP_FAIL;
  std::call_once(once, [] { err = gpio_install_isr_service(0); });
  return err == ESP_OK || err == ESP_ERR_INVALID_STATE;  // (installed by someone else: there to use)
}

// Logs a failed ESP-IDF call. A display's begin() returns false on one, so the
// gadget runs without a screen instead of rebooting in a loop.
inline bool esp_ok(esp_err_t err, const char* tag, const char* what) {
  if (err == ESP_OK) return true;
  ESP_LOGE(tag, "%s failed: %s", what, esp_err_to_name(err));
  return false;
}

// What a BandFlush result means for the person reading the log.
inline void report_band_event(const char* tag, hg::BandFlush::Event event) {
  switch (event) {
    case hg::BandFlush::Event::TimedOut:
      ESP_LOGE(tag, "LCD transfer timed out; display paused until it completes");
      break;
    case hg::BandFlush::Event::Resumed:
      ESP_LOGW(tag, "late LCD transfer completed; display resumed");
      break;
    case hg::BandFlush::Event::Failed:
      ESP_LOGE(tag, "LCD transfer failed; display updates stopped until reboot");
      break;
    case hg::BandFlush::Event::None:
      break;
  }
}

// ES8311 + ES7210 on one duplex I2S bus through esp_codec_dev. Both directions
// run at one fixed rate (they share the bit clock).
class CodecAudio {
 public:
  // 24000: the known-good xiaozhi aipi-lite pipeline is validated at 24 kHz on
  // this silicon (coeff {3072000,24000}); at 16000 playback ran ~2.3x slow.
  // Every codec board shares it; the ES8311, ES7210 and AW88298 drivers all
  // support 24 kHz as CodecAudio::begin() configures them.
  static constexpr uint32_t kRate = 24000;
  bool begin();
  uint32_t rate() const { return rate_; }
  esp_codec_dev_handle_t out() const { return out_; }
  esp_codec_dev_handle_t in() const { return in_; }
  // How CodecMic powers its ADC down between captures (MicPower).
  struct MicLink {
    bool switchable = false;  // a recording-only codec, not shared with the speaker
    i2s_chan_handle_t rx = nullptr;
    esp_codec_dev_sample_info_t format = {};
    float gain_db = 0;
  };
  MicLink mic_link() const { return mic_link_; }
  // How the speaker was opened, for CodecSpeaker::allow_power_down. The microphone's
  // format can differ on boards that route their ADC to the right slot.
  esp_codec_dev_sample_info_t out_format() const { return out_format_; }
  const char* speaker_name() const { return speaker_name_; }
  const char* mic_name() const { return mic_name_; }  // the microphone ADC begin() found, for diag

 private:
  uint32_t rate_ = kRate;
  esp_codec_dev_handle_t out_ = nullptr, in_ = nullptr;
  MicLink mic_link_;
  esp_codec_dev_sample_info_t out_format_ = {};
  const char* mic_name_ = "none";
  const char* speaker_name_ = "none";
};

class CodecMic final : public hg::AudioIn {
 public:
  bool begin(esp_codec_dev_handle_t dev, bool rmnm, const CodecAudio::MicLink& link);
  bool start(uint32_t sample_rate) override;
  void stop() override { capturing_ = false; }

 private:
  static void task(void* arg);
  esp_codec_dev_handle_t dev_ = nullptr;
  CodecAudio::MicLink link_;
  TaskHandle_t task_ = nullptr;
  bool rmnm_ = false;
  int16_t* raw_ = nullptr;
  std::atomic<bool> capturing_{false};
};

class CodecSpeaker final : public hg::AudioOut {
 public:
  bool begin(esp_codec_dev_handle_t dev, bool stereo32, uint32_t sample_rate = CodecAudio::kRate);
  bool begin(uint32_t sample_rate) override;
  void write(const int16_t* samples, size_t count) override;
  void end() override;
  void abort() override;
  bool busy() const override;
  void set_volume(uint8_t percent) override;
  size_t buffer_bytes() const override { return capacity_; }
  // While dozing: close the DAC and its I2S channel (an enabled channel holds a
  // power lock that keeps the chip out of light sleep). Only for a speaker codec
  // the microphones don't share. begin() powers it back up before playing.
  void allow_power_down(const esp_codec_dev_sample_info_t& format) {
    format_ = format;
    can_power_down_ = true;
  }
  void power_down();
  void power_up();
 private:
  static void task(void* arg);
  esp_codec_dev_handle_t dev_ = nullptr;
  uint32_t rate_ = CodecAudio::kRate;
  esp_codec_dev_sample_info_t format_ = {};
  bool can_power_down_ = false, powered_ = true;
  uint8_t volume_ = 70;
  TaskHandle_t task_ = nullptr;
  bool stereo32_ = false;
  int32_t* stereo_ = nullptr;
  bool es8311_fade_ramp_ = false;
  std::optional<hg::SpeakerPa> pa_;
  StreamBufferHandle_t buffer_ = nullptr;
  size_t capacity_ = 0;
  std::atomic<bool> open_{false};
  std::atomic<bool> draining_{false};
  std::atomic<bool> flush_{false};
  std::atomic<uint32_t> drop_bytes_{0};  // bytes dropped on overflow, reported at stream end
};

// Reads the QMI8658 at 10 Hz from its own task, on its own device handle on
// the shared bus (ESP-IDF's i2c_master serialises the transactions), maps the
// axes into the device frame and keeps EMA-smoothed milli-g in atomics. The
// task never touches hg::App; the app task polls samples() and calls
// App::on_motion directly.
#if HG_HAS_CUSTOM_IMU
class MotionInput {
 public:
  bool begin();
  // Latest smoothed sample for `diag` (0, 0, 0 before the first good read).
  void latest(int16_t& x, int16_t& y, int16_t& z) const;
  // Counts good reads: the app task forwards a sample only when this moved, so a
  // sensor that stops answering goes stale in App::motion_tick instead of repeating.
  uint32_t samples() const { return samples_.load(std::memory_order_acquire); }
  const char* chip_name() const { return bmi270_ ? "bmi270" : "qmi8658"; }

 private:
  static void task(void* arg);
  bool start_chip(bool configure);
  bool read_chip(int16_t mg[3]);
  const dev_custom_imu_config_t* cfg_ = nullptr;
  i2c_master_dev_handle_t dev_ = nullptr;
  std::unique_ptr<hg::Qmi8658> chip_;
  std::unique_ptr<hg::Bmi270> bmi270_;
  std::atomic<int16_t> x_{0}, y_{0}, z_{0};
  std::atomic<uint32_t> samples_{0};
};

#endif

// Wall time: the PCF85063 seeds the system clock at boot (UTC; days-from-
// civil, never mktime), the `timezone` setting (POSIX TZ, default UTC0)
// offsets it for display, and SNTP (pool.ntp.org) keeps both current while
// the clock face is wanted and the network is up. A sync posts a TimeSynced
// event; the app task then writes the RTC back. A user who never turns the
// clock on sends no time traffic.
class TimePort {
 public:
  // Seeds the clock when the RTC is present and valid, then applies the stored
  // timezone. Never fails: without a usable RTC the clock starts with network
  // time and the features that need it stay off until then.
  void begin(hg::Storage& storage);
  // Re-reads the `timezone` setting from storage and applies it.
  void apply_timezone(hg::Storage& storage);
  // The network came up or went down; SNTP runs while it and the demand hold.
  void set_network(bool up);
  // The clock face turned on or off: SNTP runs only while it is wanted.
  void set_wanted(bool on);
  // A sync arrived: records it and writes the RTC from the system clock.
  void on_synced();
  bool rtc_ready() const;
  const char* rtc_name() const;
  hg::json::Value diag() const;  // {valid, synced, utc} for the diag report

 private:
  static void on_sntp(struct timeval* tv);  // SNTP context: posts TimeSynced
  void sync_sntp();  // starts or stops SNTP after set_network/set_wanted
#if HG_HAS_CUSTOM_RTC
  i2c_master_dev_handle_t dev_ = nullptr;
  std::unique_ptr<hg::Pcf85063> chip_;  // one of the two, selected by the BMGR RTC device
  std::unique_ptr<hg::Rx8130> rx8130_;
  bool read_rtc(hg::WallTime& utc) { return rx8130_ ? rx8130_->read(utc) : chip_->read(utc); }
  bool write_rtc(const hg::WallTime& utc) { return rx8130_ ? rx8130_->write(utc) : chip_->write(utc); }
#endif
  bool network_up_ = false, wanted_ = false;
  bool sntp_started_ = false;
  bool synced_ = false;  // set and read on the app task
};

#if HG_HAS_CUSTOM_STC8_BATTERY
class Stc8Power final : public hg::Power {
 public:
  Stc8Power();
  bool begin();
  std::optional<hg::PowerStatus> read() override;
  bool can_power_off() const override { return false; }
  bool power_off() override { return false; }

 private:
  i2c_master_dev_handle_t dev_ = nullptr;
  hg::Stc8Battery chip_;
  int timeout_ms_ = 50;
};
#endif

// The CW2017 fuel gauge (the AI Passport's 500 mAh cell). Read-only: the cell
// profile was written by the factory firmware and the chip keeps it, so SOC is
// trusted only when it reads plausible; otherwise the voltage curve stands in.
class Cw2017Power final : public hg::Power {
 public:
  bool begin();
  std::optional<hg::PowerStatus> read() override;
  // The gauge sees no supply rail: shutdown stays with the power key.
  bool can_power_off() const override { return false; }
  bool power_off() override { return false; }
  // Cannot tell USB from the cell's own voltage; unknown counts as plugged in.
  std::optional<bool> external_power() override { return std::nullopt; }

 private:
  bool regs(uint8_t reg, uint8_t* data, size_t size);
  i2c_master_dev_handle_t dev_ = nullptr;
  uint16_t last_mv_ = 0;
};

#if HG_HAS_CUSTOM_PMIC_AXP2101 || HG_HAS_CUSTOM_M5_CORES3
class AxpPower final : public hg::Power {
 public:
  bool begin();
  std::optional<hg::PowerStatus> read() override { return chip_->read(); }
  bool power_off() override { return chip_->power_off(); }
  bool has_wake_key() const { return key_; }
  bool take_key_press() override { return key_ && chip_->take_key_press(); }
  std::optional<uint16_t> charge_current_ma() { return chip_ ? chip_->charge_current_ma() : std::nullopt; }
  std::optional<bool> external_power() override { return chip_->vbus_good(); }

 private:
  i2c_master_dev_handle_t dev_ = nullptr;
  std::unique_ptr<hg::Axp2101> chip_;
  bool key_ = false;
  std::vector<hg::CurvePoint> discharge_curve_, charge_curve_;
};
#endif

#if HG_HAS_CUSTOM_M5_CORES3
class CoreS3Board {
 public:
  bool begin();
  // The GC0308's power/reset line: AW9523B P1_0, routed through CoreS3Control.
  bool camera_power(bool on);
  // The camera ribbon's power supplies down (the counterpart of camera_power(true)'s
  // rails), leaving everything else on the same PMIC registers as it is.
  bool camera_rails_off();

 private:
  i2c_master_dev_handle_t pmic_ = nullptr, expander_ = nullptr;
  std::unique_ptr<hg::CoreS3Control> control_;
};

// The CoreS3's hg::Camera implementation (port_camera_cores3.cpp). camera_hal()
// returns nullptr on any other board; camera_hal_set_display() gives it the
// panel for the live preview (call once after the display is up). The pipeline
// starts on demand — camera_hal_begin() runs after the board's camera rails and
// reset pulse — and camera_hal_stop() is its counterpart. A failed start
// latches for the boot (camera_hal_start_failed(), and available() goes false).
hg::Camera* camera_hal();
void camera_hal_set_display(hg::Display* display);
bool camera_hal_begin();
bool camera_hal_running();
bool camera_hal_start_failed();
void camera_hal_stop();
#endif

// The M5PM1's rails, amplifier and battery. Hal::power once begin() succeeded.
class StickS3Board final : public hg::Power {
 public:
  bool begin();
  void set_amplifier(bool on);
  std::optional<hg::PowerStatus> read() override { return control_->read(); }
  bool power_off() override { return control_->power_off(); }
  std::optional<bool> external_power() override { return control_->external_power(); }

 private:
  i2c_master_dev_handle_t pm1_ = nullptr;
  std::unique_ptr<hg::StickS3Control> control_;
};

// The StopWatch's M5IOE1 (supplies, resets, amplifier) and M5PM1 (battery, red key,
// shutdown). Hal::power once begin() succeeded.
class StopWatchBoard final : public hg::Power {
 public:
  bool begin();
  void set_amplifier(bool on);
  std::optional<hg::PowerStatus> read() override { return control_->read(); }
  bool power_off() override { return control_->power_off(); }
  bool take_key_press() override { return control_->take_key_press(); }
  std::optional<bool> external_power() override { return control_->external_power(); }

 private:
  i2c_master_dev_handle_t pm1_ = nullptr;
  i2c_master_dev_handle_t ioe_ = nullptr;
  std::unique_ptr<hg::StopWatchControl> control_;
  std::vector<hg::CurvePoint> discharge_curve_, charge_curve_;
};

// Opus reply audio (port_opus.cpp). It decodes on the app task, whose stack
// CONFIG_ESP_MAIN_TASK_STACK_SIZE sizes for libopus's alloca scratch.
class OpusSpeakerDecoder final : public hg::AudioDecoder {
 public:
  ~OpusSpeakerDecoder() override;
  const char* format() const override { return "opus"; }
  bool begin(uint32_t sample_rate) override;
  int decode(const uint8_t* packet, size_t len, int16_t* pcm, size_t max_samples) override;

 private:
  ::OpusDecoder* decoder_ = nullptr;
  uint32_t rate_ = 0;
};

#if HG_HAS_CUSTOM_LATCH_POWER
class LatchPower final : public hg::Power {
 public:
  bool begin();
  std::optional<hg::PowerStatus> read() override;
  bool can_power_off() const override;
  bool usb_external_power() const;
  bool has_wake_key() const;
  bool power_off() override;
  std::optional<bool> external_power() override;
  bool take_key_press() override;
 private:
  bool charging_signal() const;
  const dev_custom_latch_power_config_t* cfg_ = nullptr;
  esp_err_t (*battery_mv_)(void*, uint16_t*) = nullptr;
  void* battery_handle_ = nullptr;
  int enable_pin_ = -1, key_pin_ = -1, charge_pin_ = -1;
  std::vector<hg::CurvePoint> curve_;
  bool key_down_ = false, key_held_ = false;
  int64_t key_since_ms_ = 0;
  adc_oneshot_unit_handle_t adc_ = nullptr;
  adc_cali_handle_t calibration_ = nullptr;
  adc_channel_t channel_ = ADC_CHANNEL_0;
};

#endif

// Over-the-air updates into the other app slot of partitions.csv. A new image
// boots on probation: it must reach Hermes (hg::App confirms it on `welcome`)
// within kConfirmWindowUs, or this rolls back to the previous one; a crash
// before then makes the bootloader roll back on its own.
class EspUpdater final : public hg::Updater {
 public:
  // Looks at the running image: if it is on probation, starts the rollback clock.
  void start();
  // The board name an image must carry (HGBOARD=<name>) to be installed.
  void expect_board(const char* name) { board_ = name ? name : ""; }
  size_t capacity() const override;
  bool begin(size_t size, std::string& error) override;
  bool write(const uint8_t* data, size_t len, std::string& error) override;
  bool finish(std::string& error) override;
  void abort() override;
  void restart() override;
  bool pending_verify() const override { return pending_; }
  void confirm() override;
  // Running and next slot, and whether this boot is on probation (for `diag`).
  hg::json::Value describe() const;

 private:
  static constexpr size_t kHeadBytes = 112;  // image + segment headers, then the app description up to its project name
  std::string board_;
  // Searches the prefix of the embedded board tag. A separate bare prefix
  // here would put a nameless copy of the tag in every image, ahead of the real one.
  hg::TagScanner board_tag_{std::string_view()};
  const void* target_ = nullptr;             // esp_partition_t
  uint32_t handle_ = 0;                      // esp_ota_handle_t
  bool open_ = false;
  bool pending_ = false;
  size_t written_ = 0;
  uint8_t head_[kHeadBytes] = {};
  void* rollback_timer_ = nullptr;           // esp_timer_handle_t
};

class Wifi {
 public:
  void begin(NvsStorage& storage);
  void reconfigure();  // join the first saved network
  // The saved networks changed through the console: rejoin unless the device is on the first one.
  void networks_changed();
  void scan_done();
  // The network the device is on, or empty.
  std::string current() const { return link_up_ ? ssid_ : std::string(); }
  void disconnected();
  void connected(hg::App& app);
  void tick(hg::App& app, uint32_t now);
  // Retry at once instead of at the next backoff slot (the user is back).
  void retry_now();
  // Whether the device runs on its battery: the retry backoff and modem sleep (outside a turn)
  // apply only then.
  std::function<bool()> on_battery;
  std::string start_setup();
  void stop_setup();
  // The temporary network's credentials, for the setup screen's QR code.
  hg::WifiSetupAp setup_ap();
  void provision(const hg::WifiCredentials& credentials);

 private:
  static void on_event(void* arg, const char* base, int32_t id, void* data);
  static esp_err_t setup_http(httpd_req_t* request);
  void join(const std::string& ssid, const std::string& password);
  // With `aim`, the station joins that access point on its channel without scanning.
  bool configure(const std::string& ssid, const std::string& password, const hg::WifiFastAp* aim = nullptr);
  void attempt(uint32_t now);
  void remember_ap();
  void forget_unsaved_ap();
  void setup_status(std::string status);
  NvsStorage* storage_ = nullptr;
  bool configured_ = false;
  hg::WifiNetworks networks_;
  hg::WifiPick pick_;
  hg::WifiFastJoin fast_;
  bool aimed_ = false;      // the station config names one access point (fast_)
  bool static_ip_ = false;  // DHCP stopped for a reused lease (CONFIG_HG_WIFI_REUSE_IP)
  std::string ssid_, password_;  // what the station is configured for
  bool link_up_ = false, scanning_ = false;
  bool auto_setup_ = false, auto_setup_tried_ = false;
  bool joining_ = false, wait_disconnect_ = false;
  uint32_t trial_at_ = 0, setup_until_ = 0, close_at_ = 0;
  hg::WifiRetry retry_;
  esp_pm_lock_handle_t attempt_lock_ = nullptr;  // light sleep would stall an attempt
  bool attempt_held_ = false;
  void hold_while_attempting();
  hg::WifiPowerSave power_save_;
  void apply_power_save(uint32_t now, const hg::App& app);
  hg::WifiCredentials candidate_{};
  httpd_handle_t http_ = nullptr;
  std::mutex setup_mutex_;
  std::string ap_name_, ap_password_, nonce_, setup_state_;
  bool accepting_setup_ = false;
};

namespace console {
// Starts the serial console REPL; lines are executed by hg::App::console on the app task.
void begin();
}

// A phone companion app over Bluetooth LE when NimBLE is enabled
// (port_ble.cpp; docs/protocol.md#phone-app-over-bluetooth). The phone writes a
// console line and reads the reply as notifications. Only a phone paired with
// the passkey this device shows gets in, and pairing is accepted only while
// open_pairing() is in effect. Call from the app task; results come back as
// Phone events.
class PhoneLink {
 public:
  // Starts the Bluetooth stack. It advertises only while pairing is open or a
  // phone is paired. False when the build has no Bluetooth or it can't start.
  bool begin(const std::string& name);
  bool open_pairing();
  void close_pairing();
  void forget();  // removes every paired phone and drops a connected one
  void set_name(const std::string& name);
};

// The device's own Tailscale node (TailTiny, components/tailtiny), for a Hermes host
// that only listens on its tailnet address (docs/tailnet.md). Call everything from
// the app task. It reports to hg::App::on_tunnel; TailTiny's own tasks never call
// the app.
class TailnetLink {
 public:
  // True when the build enables CONFIG_HG_TAILNET.
  static bool supported();
  // `name` becomes the device's tailnet hostname (lowercased, other characters as '-').
  // Runs before Wi-Fi, so before TailTiny starts: it carries out a pending forget().
  void begin(hg::App& app, const std::string& name);
  void network_up();    // Wi-Fi has an address: start the node, or move it to the new network
  void network_down();  // Wi-Fi is gone: the tunnel is too, until network_up()
  // `tailnet` or `ts_key` changed. Starting is live; stopping, or a new key for a
  // running node, restarts the device (TailTiny can't stop and start again cleanly).
  void settings_changed();
  void tick(uint32_t now);
  // Factory reset: TailTiny's keys and cached peers, erased at the next boot. False when
  // that couldn't be scheduled.
  bool forget();
  void report(hg::json::Value& r);  // the `diag` report's "tailnet" part

 private:
  void start();
  hg::App* app_ = nullptr;
  void* node_ = nullptr;   // tailtiny_t*
  std::string key_;        // the key node_ registered with (TailTiny keeps a pointer)
  std::string name_;       // its tailnet hostname, likewise
  uint32_t server_ip_ = 0; // Hermes's tailnet address in host order; 0 when it isn't one
  bool wifi_up_ = false;
  bool reset_unresolved_ = false;  // a factory-reset request begin() couldn't read or carry out
  hg::TailnetWatch watch_;
  bool restart_ = false, restart_timed_ = false;
  uint32_t next_check_ = 0, restart_at_ = 0;
};

class BmgrTouch;
class MotionInput;

namespace diag {
// What came up at boot, for the boot summary and the `diag` report.
struct Parts {
  const char* display = "none";
  const char* mic = "none";
  const char* speaker = "none";
  bool touch = false;
  bool key = false;
  const char* imu = "none";
  const char* rtc = "none";
  i2c_master_bus_handle_t i2c = nullptr;  // scanned by `diag`
  MotionInput* motion = nullptr;          // latest sample for the report
  TimePort* time = nullptr;       // time state for the report
  const BmgrTouch* touch_input = nullptr;
};

// Starts keeping a RAM copy of recent log lines. Call first in app_main.
void begin();
void set_parts(const Parts& parts);
// Reset reason, build, memory and parts, logged once the drivers are up.
void log_boot_summary();
// The port's half of the console's `diag` report (hg::App::on_diag).
void report(hg::json::Value& r);
// A whole `@diag` reply from the port alone, for when the app task doesn't answer:
// memory, tasks, events, touch and the last crash. Safe from any task.
std::string report_without_app();
// The log copy, oldest line first (hg::App::recent_log). After a restart that kept
// RAM, it opens with the previous boot's lines between `@log` marker lines.
std::string recent_log();
}  // namespace diag

}  // namespace hgp
