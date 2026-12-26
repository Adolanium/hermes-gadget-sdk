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
#include <vector>

#include "freertos/FreeRTOS.h"  // must precede every other FreeRTOS header

#include "board.hpp"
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
#include "power_key.hpp"
#include "speaker_pa.hpp"
#include "speaker_underruns.hpp"
#include "tag_scanner.hpp"
#include "tailnet_watch.hpp"
#include "wifi_fast.hpp"
#include "wifi_fails.hpp"
#include "wifi_pick.hpp"
#include "wifi_power.hpp"
#include "wifi_retry.hpp"
#include "wifi_return.hpp"
#include "hg/link_policy.hpp"
#include "ws_link.hpp"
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
#include "bq27220.hpp"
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
#include "hg/app.hpp"
#include "hg/hal.hpp"
#include "hg/relay_link.hpp"
#include "hg/setup.hpp"
#include "hg/wifi_networks.hpp"

struct OpusDecoder;  // libopus (opus.h); only port_opus.cpp includes it
struct OpusEncoder;
struct ble_l2cap_event;  // NimBLE (host/ble_l2cap.h); only port_ble_relay.cpp includes it
struct ble_l2cap_chan;
struct ble_npl_event;

namespace hgp {

// ---------------------------------------------------------------------------
// Events

enum class EventType : uint8_t { NetUp, NetDown, WsOpen, WsText, WsBinary, WsClosed, Mic, Console, Touch, Key,
                                 WifiStarted, WifiDisconnected, WifiProvision, WifiScanDone, Encoder, Phone, TimeSynced,
                                 RelayOpen, RelayText, RelayBinary, RelayClosed };

// Payload of Phone events (posted by the Bluetooth host task).
struct PhoneSample {
  enum class Kind : uint8_t { Passkey, Paired, Failed, Status };
  Kind kind;
  uint32_t passkey;  // Passkey: the code to show
  uint32_t window;   // Passkey and outcome belong to this pairing window
  uint8_t paired;    // Status: phones paired
  bool connected;    // Status: one is connected now
};

// Payloads of Touch, Key and Encoder events (posted by the input task).
struct TouchSample {
  bool touching;
  int16_t x, y;
};
struct KeySample {
  bool pressed;
};
struct EncoderSample {
  int8_t direction;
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
// For a sender that must not wait where it builds its events (under a lock):
// copy() each payload there, then post_copied() the events once the lock is
// released. copy() returns null when out of memory, logged and counted as a drop;
// post_copied() takes ev.data, and frees it (logged and counted) when the queue is full.
uint8_t* copy(const void* data, size_t len);
bool post_copied(const Event& ev);
bool pending();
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
  // Boards with BoardConfig::light_sleep: keeps the chip out of light sleep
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
  bool erase_checked(std::string_view key) override;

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

// ESP-IDF RGB timing bus; ST7701 additionally uses 3-wire SPI commands.
class RgbDisplay final : public hg::Display {
 public:
  bool begin(const LcdConfig& cfg, i2c_master_bus_handle_t bus);
  hg::DisplayInfo info() const override;
  uint16_t* framebuffer() override { return fb_; }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;
  const char* controller_name() const {
    return cfg_.rgb.controller == RgbController::St7701 ? "st7701-rgb"
           : cfg_.rgb.controller == RgbController::St7262 ? "st7262-rgb" : "ili6122-rgb";
  }

 private:
#if SOC_LCD_RGB_SUPPORTED
  static bool on_color_done(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_data_t* edata, void* ctx);
#endif
  LcdConfig cfg_{};
  esp_lcd_panel_io_handle_t io_ = nullptr;
  esp_lcd_panel_handle_t panel_ = nullptr;
  i2c_master_dev_handle_t expander_ = nullptr;
  uint16_t* fb_ = nullptr;
  bool draw_failed_ = false;
  uint16_t* staging_ = nullptr;
  SemaphoreHandle_t done_ = nullptr;
};

#if SOC_MIPI_DSI_SUPPORTED
// CrowPanel Advanced P4 MIPI-DSI panel. DSI pins are dedicated SoC peripherals.
class DsiDisplay final : public hg::Display {
 public:
  bool begin(const LcdConfig& cfg, const DsiPanelConfig& dsi);
  hg::DisplayInfo info() const override;
  uint16_t* framebuffer() override { return fb_; }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;
  const char* controller_name() const { return controller_name_; }

 private:
  static bool on_color_done(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t* event, void* ctx);
  bool wait_copy(uint32_t timeout_us);
  LcdConfig cfg_{};
  DsiPanelConfig dsi_{};
  const char* controller_name_ = "ek79007-dsi";  // set to the panel actually created
  esp_lcd_dsi_bus_handle_t bus_ = nullptr;
  esp_lcd_panel_io_handle_t io_ = nullptr;
  esp_lcd_panel_handle_t panel_ = nullptr;
  uint16_t* fb_ = nullptr;
  uint16_t* transform_fb_ = nullptr;  // optional mirrored DSI scanout source
  bool use_dma2d_ = true;
  std::atomic<uint32_t> flushes_{0};
};
#endif
class SpiDisplay final : public hg::Display {
 public:
  bool begin(const LcdConfig& cfg, i2c_master_bus_handle_t bus);
  const char* controller_name() const { return controller_name_; }
  hg::DisplayInfo info() const override;
  uint16_t* framebuffer() override { return fb_; }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;
  // A board with no PSRAM holds a band of rows instead of the whole panel.
  int framebuffer_rows() const override { return frame_rows_ < cfg_.height ? frame_rows_ : 0; }
  void set_frame_origin(int y) override { frame_origin_ = y; }
  bool take_redraw_request() override { return repaint_.exchange(false, std::memory_order_relaxed); }
  std::function<void(uint8_t)> board_backlight;

 private:
  static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* edata, void* ctx);
  LcdConfig cfg_{};
  const char* controller_name_ = "st7789";
  esp_lcd_panel_io_handle_t io_ = nullptr;
  esp_lcd_panel_handle_t panel_ = nullptr;
  uint16_t* fb_ = nullptr;
  uint16_t* bounce_ = nullptr;  // DMA-capable staging rows
  SemaphoreHandle_t done_ = nullptr;
  std::optional<hg::BandFlush> bands_;
  int frame_rows_ = 0;  // panel rows fb_ holds (the whole panel unless it is banded)
  int frame_origin_ = 0;  // panel row the first framebuffer row maps to
  std::atomic<bool> repaint_{false};  // a transfer was lost: redraw the screen
  bool paused_ = false;  // a banded flush timed out and its transfer is still pending
};

// I2S MEMS microphone: a reader task posts 20 ms PCM16 chunks while capturing.
class I2sMic final : public hg::AudioIn {
 public:
  bool begin(const I2sMicConfig& cfg);
  bool start(uint32_t sample_rate) override;
  void stop() override;

 private:
  static void task(void* arg);
  i2s_chan_handle_t rx_ = nullptr;
  uint32_t rate_ = 16000;
  bool pdm_ = false;  // PDM capture yields 16-bit samples; I2S yields 32-bit
  std::atomic<bool> capturing_{false};
};

// I2S amplifier fed from a stream buffer by a writer task.
// Speaker tasks time their underruns (speaker_underruns.hpp) with this clock and log
// them in one line when a stream has finished playing (port_audio.cpp).
uint32_t speaker_now_ms();
void log_underruns(const char* tag, const hg::SpeakerUnderruns::Totals& t);

// Three short beeps from the chip's own DAC, on the pin the board's amplifier
// input hangs off (BoardConfig::speaker_dac), so the amplifier and speaker can be
// checked before the gadget can play a reply. Blocks for about 0.6 s; a board
// whose pin is not a DAC output does nothing. port_dac.cpp.
bool dac_beep(int gpio);

class I2sSpeaker final : public hg::AudioOut {
 public:
  bool begin(const I2sSpeakerConfig& cfg);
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
  StreamBufferHandle_t buffer_ = nullptr;
  size_t capacity_ = 0;
  std::atomic<uint32_t> rate_{16000};
  std::atomic<bool> open_{false};
  std::atomic<bool> draining_{false};
  std::atomic<bool> flush_{false};
  std::atomic<uint8_t> volume_{70};
};

#if SOC_MIPI_DSI_SUPPORTED
// P4-only I2S speaker path with stereo framing and amplifier control.
class P4I2sSpeaker final : public hg::AudioOut {
 public:
  bool begin(const I2sSpeakerConfig& pins, const P4SpeakerConfig& cfg);
  bool begin(uint32_t sample_rate) override;
  void write(const int16_t* samples, size_t count) override;
  void end() override;
  void abort() override;
  bool busy() const override;
  void set_volume(uint8_t percent) override { volume_ = percent; }
  size_t buffer_bytes() const override { return capacity_; }

 private:
  static void task(void* arg);
  void set_pa(bool on);
  i2s_chan_handle_t tx_ = nullptr;
  StreamBufferHandle_t buffer_ = nullptr;
  size_t capacity_ = 0;
  std::atomic<uint32_t> rate_{16000};
  std::atomic<bool> open_{false};
  std::atomic<bool> draining_{false};
  std::atomic<bool> flush_{false};
  std::atomic<bool> flush_done_{true};
  int pa_ = -1;
  bool pa_active_low_ = false;
  bool stereo_ = true;
  bool left_align_ = true;
  std::atomic<uint8_t> volume_{70};
};
#endif
// I80 (8-bit parallel) ST7789 panel via esp_lcd. Panels on LCD modules that
// wire the controller to a parallel bus rather than SPI, e.g. LilyGO's
// T-Display-S3. Same framebuffer and bounce-buffer scheme as SpiDisplay.
class ParallelDisplay final : public hg::Display {
 public:
  bool begin(const LcdConfig& cfg, int power_pin);
  hg::DisplayInfo info() const override;
  uint16_t* framebuffer() override { return fb_; }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;

 private:
  static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* edata, void* ctx);
  LcdConfig cfg_{};
  esp_lcd_i80_bus_handle_t i80_ = nullptr;
  esp_lcd_panel_io_handle_t io_ = nullptr;
  esp_lcd_panel_handle_t panel_ = nullptr;
  uint16_t* fb_ = nullptr;
  uint16_t* bounce_ = nullptr;  // DMA-capable staging rows
  int bounce_rows_ = 0;
  uint8_t backlight_level_ = 0;
  SemaphoreHandle_t done_ = nullptr;
  std::optional<hg::BandFlush> bands_;
};

// QSPI AMOLED (CO5300) via esp_lcd panel IO. Same framebuffer and bounce-buffer
// scheme as SpiDisplay; the controller wants even window coordinates.
class AmoledDisplay final : public hg::Display {
 public:
  bool begin(const AmoledConfig& cfg);
  hg::DisplayInfo info() const override;
  uint16_t* framebuffer() override { return fb_; }
  void flush(uint16_t y0, uint16_t y1) override;
  void set_backlight(uint8_t percent) override;

 private:
  bool blank_margins();
  static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* edata, void* ctx);
  void command(uint8_t cmd, const uint8_t* data, size_t len);
  AmoledConfig cfg_{};
  esp_lcd_panel_io_handle_t io_ = nullptr;
  uint16_t* fb_ = nullptr;
  uint16_t* bounce_ = nullptr;
  SemaphoreHandle_t done_ = nullptr;
  std::optional<hg::BandFlush> bands_;
  bool panel_on_ = true;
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

// Pulses the board's TCA9554 reset lines before the display and touch start.
bool tca9554_reset(i2c_master_bus_handle_t bus, const ExpanderResetConfig& reset);
// Holds TCA9554 enable, reset and backlight levels. Keeps the I2C device.
bool tca9554_levels_begin(i2c_master_bus_handle_t bus, const ExpanderLevelConfig& levels);
// On when percent > 0. No effect until tca9554_levels_begin succeeds.
void tca9554_backlight(uint8_t percent);
// Drives ExpanderLevelConfig::power_hold low (a PCA9535 board's battery supply latch).
// False when no latch was configured or the write failed.
bool expander_power_off();

// M5Stack Tab5 PI4IOE5V6416 pair (port_tab5.cpp). P4-only; call before Wi-Fi.
bool tab5_begin(i2c_master_bus_handle_t bus);
void tab5_set_amplifier(bool on);

namespace i2c {
// The board's shared I2C master bus (created on first use).
i2c_master_bus_handle_t bus(const I2cBusConfig& cfg);
// A second bus on the other I2C controller, for a touch controller wired apart.
i2c_master_bus_handle_t touch_bus(const I2cBusConfig& cfg);
}

// Codec ADC/DAC on one duplex I2S bus through esp_codec_dev. Both directions
// run at the board's configured rate because they share the bit clock.
class CodecAudio {
 public:
  bool begin(const CodecAudioConfig& cfg, i2c_master_bus_handle_t bus);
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
  // format can differ (CodecAudioConfig::mic_right_slot).
  esp_codec_dev_sample_info_t out_format() const { return out_format_; }
  const char* mic_name() const { return mic_name_; }  // the microphone ADC begin() found, for diag

 private:
  i2s_chan_handle_t tx_ = nullptr, rx_ = nullptr;
  esp_codec_dev_handle_t out_ = nullptr, in_ = nullptr;
  MicLink mic_link_;
  esp_codec_dev_sample_info_t out_format_ = {};
  bool es7243_fitted_ = false;  // an ES7243 answered in place of the configured ES7243E
  const char* mic_name_ = "none";
};

class CodecMic final : public hg::AudioIn {
 public:
  bool begin(esp_codec_dev_handle_t dev, const CodecAudioConfig& cfg, const CodecAudio::MicLink& link);
  bool start(uint32_t sample_rate) override;
  void stop() override { capturing_ = false; }

 private:
  static void task(void* arg);
  esp_codec_dev_handle_t dev_ = nullptr;
  CodecAudio::MicLink link_;
  TaskHandle_t task_ = nullptr;
  bool rmnm_ = false;
  uint8_t rmnm_slot_ = 0;
  hg::MicEq eq_;
  int16_t* raw_ = nullptr;
  std::atomic<bool> capturing_{false};
};

class CodecSpeaker final : public hg::AudioOut {
 public:
  bool begin(esp_codec_dev_handle_t dev, bool stereo32, int pa, uint32_t sample_rate);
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
  // An amplifier enable that isn't an ESP32 pin (StickS3: behind the M5PM1).
  // Used when begin() gets no PA pin; set it before begin().
  std::function<void(bool)> board_pa;
  // The board's ES8311 DAC fade ramp (CodecAudioConfig::dac_fade_ramp), written again when
  // power_up() reopens the codec. Set it before begin().
  bool es8311_fade_ramp = false;
  // The codec is an ES8389, whose driver mutes the microphone instead of the DAC
  // (set_dac_mute in port_codec.cpp). Set it before begin().
  bool es8389 = false;

 private:
  static void task(void* arg);
  esp_codec_dev_handle_t dev_ = nullptr;
  esp_codec_dev_sample_info_t format_ = {};
  bool can_power_down_ = false, powered_ = true;
  uint8_t volume_ = 70;
  TaskHandle_t task_ = nullptr;
  bool stereo32_ = false;
  uint32_t rate_ = 24000;
  int32_t* stereo_ = nullptr;
  std::optional<hg::SpeakerPa> pa_;  // set when this speaker, not esp_codec_dev, drives the PA pin
  StreamBufferHandle_t buffer_ = nullptr;
  size_t capacity_ = 0;
  std::atomic<bool> open_{false};
  std::atomic<bool> draining_{false};
  std::atomic<bool> flush_{false};
  std::atomic<uint32_t> drop_bytes_{0};  // bytes dropped on overflow, reported at stream end
};

// Polls a touchscreen, a key mirrored on an I/O expander and a rotary encoder
// from its own task (some controllers need a pause between write and read) and
// posts Touch, Key and Encoder events to the app task.
class TouchInput {
 public:
  bool begin(const TouchConfig& touch, const ExpanderKeyConfig& key, const EncoderConfig& encoder,
             i2c_master_bus_handle_t bus, i2c_master_bus_handle_t key_bus = nullptr);
  bool has_touch() const { return touch_dev_ != nullptr || managed_touch_ != nullptr; }
  bool has_key() const { return key_dev_ != nullptr; }
  void nudge();  // ends the task's wait now, e.g. so a doze's end re-arms the INT edge at once
  // The touch_wake setting: off, a doze leaves INT quiet instead of arming it as a wake source.
  void set_wakes(bool on) { wakes_ = on; nudge(); }
  // Counters for `diag`, safe to read from any task: whether the task still runs, how its
  // reads go, and whether its events reach the app. A touch that stops answering, a task
  // that stopped running and a full event queue each show as a different number here.
  hg::json::Value stats() const;

 private:
  static void task(void* arg);
  bool read_touch(TouchSample& out);
  bool begin_gt911(i2c_master_bus_handle_t bus);
  bool begin_box_touch(i2c_master_bus_handle_t bus);
  void gate_on_int();
  static void on_int(void* arg);
  static void on_encoder_edge(void* arg);  // IRAM: steps the quadrature decoder per edge
  static void on_encoder_a_edge(void* arg);  // IRAM: pulse-per-detent channel A
  static void on_encoder_b_edge(void* arg);  // IRAM: pulse-per-detent channel B
  void IRAM_ATTR encoder_pulse(int8_t channel);  // +1 = channel A, -1 = channel B; direction maps at post
  bool may_read(bool was_touching);
  void arm_sleep_wake(bool dozing);
  static esp_err_t on_sleep_exit(int64_t slept_us, void* arg);  // IRAM: a low INT after light sleep
  void wait(uint32_t ms);
  bool read_key(bool& pressed);
  bool read_port(uint8_t& value);  // the key expander's input port 0
  bool key_level(uint8_t port) const;
  TouchConfig touch_{};
  ExpanderKeyConfig key_{};
  i2c_master_dev_handle_t touch_dev_ = nullptr;
  i2c_master_dev_handle_t key_dev_ = nullptr;
  esp_lcd_touch_handle_t managed_touch_ = nullptr;
  bool int_gated_ = false;                // FT5x06 with INT: read after an edge or with a finger down
  std::atomic<bool> int_pending_{false};  // an edge since the last read
  bool sleep_wake_ = false;               // touch_.int_wakes, and the INT gate and sleep hook are in place
  bool sleep_wake_armed_ = false;         // dozing: INT's edge ISR is off (and INT wakes light sleep if wakes_)
  std::atomic<bool> wakes_{true};         // the touch_wake setting
  bool quiet_ = false;                    // this doze leaves INT quiet (wakes_ was off when it began)
  void* task_ = nullptr;                  // the touch task, woken by an edge
  gpio_num_t encoder_a_ = GPIO_NUM_NC;
  gpio_num_t encoder_b_ = GPIO_NUM_NC;
  volatile uint8_t encoder_state_ = 0;      // last A/B sample (ISR-written)
  volatile int8_t encoder_accumulator_ = 0;  // quadrature steps toward the next detent (ISR-written)
  int8_t encoder_steps_ = 4;                 // EncoderConfig::steps_per_detent
  std::atomic<uint32_t> encoder_edges_{0}, encoder_detents_{0};  // for stats()
  std::atomic<bool> int_low_{false};         // the expander INT bit at the last poll (stats())
  std::atomic<int8_t> encoder_pending_{0};   // whole detents waiting for the task to post
  bool encoder_pulse_per_detent_ = false;    // knob-ring encoder: channel = direction
  volatile int8_t encoder_first_ = 0;        // leading channel of the current detent (0 = idle)
  volatile int64_t encoder_pair_deadline_us_ = 0;  // solo-pulse timeout (task checks it)
  volatile int64_t last_edge_us_ = INT64_MIN;  // per-edge debounce (ISR-written)
  // For stats(). Written by the task, and int_edges_ by the INT handler.
  std::atomic<uint32_t> reads_{0}, read_errors_{0}, error_streak_{0}, int_edges_{0}, posted_{0}, post_drops_{0};
  std::atomic<int64_t> last_read_us_{0}, last_loop_us_{0};
};

// Reads the QMI8658 at 10 Hz from its own task, on its own device handle on
// the shared bus (ESP-IDF's i2c_master serialises the transactions), maps the
// axes into the device frame and keeps EMA-smoothed milli-g in atomics. The
// task never touches hg::App; the app task polls samples() and calls
// App::on_motion directly.
class MotionInput {
 public:
  bool begin(const ImuConfig& cfg, i2c_master_bus_handle_t bus);
  // Latest smoothed sample for `diag` (0, 0, 0 before the first good read).
  void latest(int16_t& x, int16_t& y, int16_t& z) const;
  // Counts good reads: the app task forwards a sample only when this moved, so a
  // sensor that stops answering goes stale in App::motion_tick instead of repeating.
  uint32_t samples() const { return samples_.load(std::memory_order_acquire); }
  const char* chip_name() const { return cfg_.chip == ImuChip::Bmi270 ? "bmi270" : "qmi8658"; }

 private:
  static void task(void* arg);
  bool start_chip();
  bool read_chip(int16_t mg[3]);
  ImuConfig cfg_{};
  i2c_master_dev_handle_t dev_ = nullptr;
  std::unique_ptr<hg::Qmi8658> chip_;
  std::unique_ptr<hg::Bmi270> bmi270_;
  std::atomic<int16_t> x_{0}, y_{0}, z_{0};
  std::atomic<uint32_t> samples_{0};
};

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
  void begin(const RtcConfig& cfg, i2c_master_bus_handle_t bus, hg::Storage& storage);
  // Re-reads the `timezone` setting from storage and applies it.
  void apply_timezone(hg::Storage& storage);
  // The network came up or went down; SNTP runs while it and the demand hold.
  void set_network(bool up);
  // The clock face turned on or off: SNTP runs only while it is wanted.
  void set_wanted(bool on);
  // A sync arrived: records it and writes the RTC from the system clock.
  void on_synced();
  bool rtc_ready() const { return chip_ != nullptr || rx8130_ != nullptr; }
  const char* rtc_name() const { return rx8130_ ? "rx8130" : chip_ ? "pcf85063" : "none"; }
  hg::json::Value diag() const;  // {valid, synced, utc} for the diag report

 private:
  static void on_sntp(struct timeval* tv);  // SNTP context: posts TimeSynced
  void sync_sntp();  // starts or stops SNTP after set_network/set_wanted
  i2c_master_dev_handle_t dev_ = nullptr;
  std::unique_ptr<hg::Pcf85063> chip_;  // one of the two, by RtcConfig::chip
  std::unique_ptr<hg::Rx8130> rx8130_;
  bool read_rtc(hg::WallTime& utc) { return rx8130_ ? rx8130_->read(utc) : chip_->read(utc); }
  bool write_rtc(const hg::WallTime& utc) { return rx8130_ ? rx8130_->write(utc) : chip_->write(utc); }
  bool network_up_ = false, wanted_ = false;
  bool sntp_started_ = false;
  bool synced_ = false;  // set and read on the app task
};

#if SOC_MIPI_DSI_SUPPORTED
class Stc8Power final : public hg::Power {
 public:
  Stc8Power();
  bool begin(i2c_master_bus_handle_t bus);
  std::optional<hg::PowerStatus> read() override;
  bool can_power_off() const override { return false; }
  bool power_off() override { return false; }

 private:
  i2c_master_dev_handle_t dev_ = nullptr;
  hg::Stc8Battery chip_;
};
#endif

// The CW2017 fuel gauge (the AI Passport's 500 mAh cell). Read-only: the cell
// profile was written by the factory firmware and the chip keeps it, so SOC is
// trusted only when it reads plausible; otherwise the voltage curve stands in.
class Cw2017Power final : public hg::Power {
 public:
  bool begin(i2c_master_bus_handle_t bus);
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

// The BQ27220 fuel gauge (drivers/bq27220.hpp). Starts without a cell fitted too.
class Bq27220Power final : public hg::Power {
 public:
  Bq27220Power();
  bool begin(i2c_master_bus_handle_t bus);
  std::optional<hg::PowerStatus> read() override;
  bool can_power_off() const override { return false; }
  bool power_off() override { return false; }
  std::optional<bool> external_power() override { return chip_.external_power(); }

 private:
  i2c_master_bus_handle_t bus_ = nullptr;
  i2c_master_dev_handle_t dev_ = nullptr;
  hg::Bq27220 chip_;
  int logged_ma_ = 0;  // the current last logged
  int quiet_reads_ = 0;
};

class AxpPower final : public hg::Power {
 public:
  bool begin(i2c_master_bus_handle_t bus);
  bool enable_audio_supply() { return chip_ && chip_->enable_aldo1_3v3(); }
  std::optional<hg::PowerStatus> read() override { return chip_->read(); }
  bool power_off() override { return chip_->power_off(); }
  // For boards whose PWR key reaches only the AXP2101 (BoardConfig::axp_power_key).
  void use_power_key();
  bool take_key_press() override { return key_ && chip_->take_key_press(); }
  void use_curves(hg::Curve discharge, hg::Curve charge) {
    if (chip_ && discharge) chip_->use_curves(discharge, charge);
  }
  std::optional<uint16_t> charge_current_ma() { return chip_ ? chip_->charge_current_ma() : std::nullopt; }
  std::optional<bool> external_power() override { return chip_->vbus_good(); }

 private:
  i2c_master_dev_handle_t dev_ = nullptr;
  std::unique_ptr<hg::Axp2101> chip_;
  bool key_ = false;
};

class CoreS3Board {
 public:
  bool begin(i2c_master_bus_handle_t bus);
  void set_backlight(uint8_t percent);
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

// The M5PM1's rails, amplifier and battery. Hal::power once begin() succeeded.
class StickS3Board final : public hg::Power {
 public:
  bool begin(i2c_master_bus_handle_t bus);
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
  bool begin(i2c_master_bus_handle_t bus);
  void set_amplifier(bool on);
  void use_curves(hg::Curve discharge, hg::Curve charge) {
    if (control_ && discharge) control_->use_curves(discharge, charge);
  }
  std::optional<hg::PowerStatus> read() override { return control_->read(); }
  bool power_off() override { return control_->power_off(); }
  bool take_key_press() override { return control_->take_key_press(); }
  std::optional<bool> external_power() override { return control_->external_power(); }

 private:
  i2c_master_dev_handle_t pm1_ = nullptr;
  i2c_master_dev_handle_t ioe_ = nullptr;
  std::unique_ptr<hg::StopWatchControl> control_;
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

// Opus mic audio for the phone relay (port_opus.cpp): mono, VoIP, 24 kbps VBR.
// The app task waits for the hg-opus worker, whose stack holds libopus's alloca scratch.
class OpusMicEncoder final : public hg::AudioEncoder {
 public:
  ~OpusMicEncoder() override;
  const char* format() const override { return "opus"; }
  bool begin(uint32_t sample_rate) override;
  int encode(const int16_t* pcm, size_t samples, uint8_t* out, size_t max_out) override;
  uint32_t max_encode_us() const { return max_us_; }

 private:
  // libopus (built with USE_ALLOCA) needs about 28 KB of stack for one encode,
  // more than the app task has, so encode() runs it on this worker and waits.
  static void task(void* self);
  bool start_worker();
  ::OpusEncoder* encoder_ = nullptr;
  uint32_t rate_ = 0;
  uint32_t max_us_ = 0;
  TaskHandle_t task_ = nullptr;
  SemaphoreHandle_t start_ = nullptr;
  SemaphoreHandle_t done_ = nullptr;
  const int16_t* job_pcm_ = nullptr;
  size_t job_samples_ = 0;
  uint8_t* job_out_ = nullptr;
  size_t job_max_out_ = 0;
  int job_result_ = -1;
};

class LatchPower final : public hg::Power {
 public:
  bool begin(const LatchPowerConfig& cfg);
  std::optional<hg::PowerStatus> read() override;
  bool can_power_off() const override { return cfg_.power_off_supported; }
  bool power_off() override;
  std::optional<bool> external_power() override;
  bool take_key_press() override;
  // A supply latch that isn't an ESP32 pin (the SenseCAP Watcher's PCA9535 P1.2).
  // Used by power_off() when the config has no enable pin; set it before the app starts.
  std::function<bool()> board_power_off;

 private:
  bool charging_signal() const;
  LatchPowerConfig cfg_{};
  hg::PowerKey key_;
  adc_oneshot_unit_handle_t adc_ = nullptr;
  adc_cali_handle_t calibration_ = nullptr;
  adc_channel_t channel_ = ADC_CHANNEL_0;
};

class Buttons {
 public:
  void begin(const ButtonConfig& cfg, const AdcButtonConfig& ladder);
  void poll(hg::App& app);  // call every ~10 ms from the app task

 private:
  struct Button {
    int gpio = -1;
    hg::Button id = hg::Button::Talk;
    bool pressed = false;
    uint8_t stable = 0;
  };
  void poll_gpio(hg::App& app);
  void poll_ladder(hg::App& app);
  int ladder_window(int mv) const;
  Button buttons_[4];
  // A resistor ladder of keys on one ADC pin. `key_` is the window the reading
  // currently sits in (-1 = released); `pending_` the window it is moving to.
  AdcButtonConfig ladder_cfg_{};
  adc_oneshot_unit_handle_t ladder_ = nullptr;
  adc_cali_handle_t ladder_calibration_ = nullptr;
  adc_channel_t ladder_channel_ = ADC_CHANNEL_0;
  int key_ = -1;
  int pending_ = -1;
  // When the reading last started sitting in `pending_`: the debounce clock, and
  // nothing else — a bounce that leaves and returns restarts it.
  int64_t pending_since_us_ = 0;
  // When `key_` was confirmed: the hold and cancel clocks, which a reading that
  // leaves and returns to the same key must not restart.
  int64_t key_since_us_ = 0;
  // The key is down but its press has not been reported yet: it is the
  // cancel-long-press key, and a tap-mode recording is open or a question is on
  // screen, so holding it must cancel instead of sending or answering yes.
  // Reported on release, or replaced by a CANCEL tap at the hold threshold.
  bool deferred_press_ = false;
  bool cancelled_ = false;  // a long press turned the key into Cancel
};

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
  // Searches for the first 8 bytes of board_tag(): a separate "HGBOARD=" literal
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
  // `radio_powered` false (the Tab5's C6 left unpowered by a failed expander): the network
  // stack starts, but the radio is never initialised and every Wi-Fi call below is a no-op,
  // so start-up continues to the console in a degraded mode.
  void begin(NvsStorage& storage, bool radio_powered = true);
  bool radio() const { return radio_; }
  // Joins a saved network: the first one in range, or with `first` the first one, without looking.
  void reconfigure(bool first = false);
  // The saved networks changed. The link stays while its network is still saved as it was; with
  // `first` (the user named that network), only while it is the first one.
  void networks_changed(bool first);
  void scan_done(const hg::App& app);
  // Pass over the current network and join another saved one, now.
  void next_network();
  // Join this saved network now, whatever the order; false during phone setup. One try: if it
  // fails, the order decides again.
  bool jump(const std::string& ssid);
  hg::WifiView view(const std::vector<std::string>& names) const;
  void check();  // the user asks: scan once for view(), and go to a network higher in the order
  // The network the device is on, or empty.
  std::string current() const { return link_up_ ? ssid_ : std::string(); }
  void disconnected();
  bool connected(hg::App& app);  // false while a setup attempt cannot be used
  void tick(hg::App& app, uint32_t now);
  // Retry at once instead of at the next backoff slot (the user is back).
  void retry_now();
  // Whether the device runs on its battery: the retry backoff and modem sleep (outside a turn)
  // apply only then.
  std::function<bool()> on_battery;
  std::string start_setup();
  void stop_setup();
  bool setup_closing() const { return closing_ap_; }
  // The temporary network's credentials, for the setup screen's QR code.
  hg::WifiSetupAp setup_ap();
  void provision(hg::App& app, const hg::WifiCredentials& credentials);

 private:
  static void on_event(void* arg, const char* base, int32_t id, void* data);
  static esp_err_t setup_http(httpd_req_t* request);
  void leave();  // stop whatever is under way and drop the link
  void join_failed(const std::string& why);
  void say_joining();  // the screen names the network being tried
  void join(const std::string& ssid, const std::string& password);
  void search();  // scan, then join the first saved network in range
  void move_to(size_t index, uint8_t channel, bool fast);  // leave this network for that one
  void look_around(hg::App& app, uint32_t now);
  void end_look(uint32_t now);
  // With `aim`, the station joins that access point on its channel without scanning. With
  // `channel`, it looks there first: a scan just saw the network on it.
  bool configure(const std::string& ssid, const std::string& password, const hg::WifiFastAp* aim = nullptr,
                 uint8_t channel = 0);
  void attempt(uint32_t now);
  void try_network(size_t index, uint8_t channel, bool fast);
  std::vector<std::string> saved_names() const;
  void remember_ap();
  void forget_unsaved_ap();
  void setup_status(std::string status);
  void outdate_setup_page(bool saved = false);
  void list_networks(const hg::App& app);  // into setup_list_
  NvsStorage* storage_ = nullptr;
  bool radio_ = false;
  bool configured_ = false;
  hg::WifiNetworks networks_;
  hg::WifiPick pick_;
  hg::WifiFastJoin fast_;
  bool aimed_ = false;      // the station config names one access point (fast_)
  // Leaving a network posts one disconnect event, which can arrive while the next attempt runs.
  bool leaving_ = false;
  unsigned scan_misses_ = 0;  // scans in a row that didn't start or never finished
  // A scan while connected: for a network higher in the order, or for any other one
  // because this one doesn't lead to Hermes (wifi_return.hpp), or since the user asked (check()).
  enum class Look : uint8_t { None, Better, Other, Check };
  Look look_ = Look::None;
  uint32_t look_at_ = 0;
  std::vector<std::pair<std::string, int8_t>> seen_;  // the saved networks the last scan saw
  uint32_t seen_at_ = 0;
  bool scanned_ = false;
  hg::WifiFails fails_;
  hg::WifiReturn return_;
  hg::WifiReach reach_;
  uint32_t answers_at_join_ = 0;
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
  hg::json::Value setup_list_;  // for the page: the saved networks and where they are
  uint32_t setup_listed_at_ = 0;
  bool list_saved_ = false;  // without a join: followed once setup closes, no join until then
  unsigned setup_attempt_ = 0;  // never repeated, so that a page knows its own; guarded with setup_state_ by setup_mutex_
  bool accepting_setup_ = false;
  bool save_failed_ = false, closing_ap_ = false;
  uint32_t retry_close_at_ = 0;
};

namespace console {
// Starts the serial console REPL; lines are executed by hg::App::console on the app task.
void begin();
}

// The phone relay's L2CAP channel (docs/protocol.md#relay-over-bluetooth).
constexpr uint16_t kRelayPsm = 0x0081;
// True for a connection that is encrypted with a bonded phone's authenticated keys (NimBLE host task).
bool phone_trusted(uint16_t conn);
// Starts the relay's L2CAP server; port_ble.cpp calls it from NimBLE's sync (port_ble_relay.cpp).
void ble_relay_on_sync();
void ble_relay_on_reset();  // NimBLE host task
void ble_relay_revoke();    // app task, before revoking the bond and waiting for the host

// A phone companion app over Bluetooth LE, on boards with BoardConfig::bluetooth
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
  bool forget();  // waits for the host to confirm the erase
  static bool allows_command(uint32_t generation);
  static bool current_generation(uint32_t generation);
  static bool current_pairing(uint32_t window);
  static bool take_pairing_interruption();
  void set_name(const std::string& name);
  // A bonded phone is connected over an encrypted, authenticated link.
  bool ready() const;
  // Sets the relay characteristic's "relay wanted" flag and notifies the phone.
  void set_relay_wanted(bool wanted);
  // Notifies the relay characteristic again, unchanged: keeps the phone app awake.
  void nudge_relay();
};

// Hermes through the phone (port_ble_relay.cpp): an L2CAP channel to the phone
// app, which opens the WebSocket for the device. connect() raises the relay
// characteristic's "relay wanted" flag; once the phone opens the channel, the
// session starts. Events come back as Relay* events tagged with generation().
//
// Threads: the app task calls connect/send/close; NimBLE's host task delivers
// channel events and received bytes, writes queued bytes to the channel and runs
// the session's pings. Only the host task calls NimBLE's channel functions, so a
// channel can't be freed under a call. mutex_ guards link_; nothing holding it
// calls into NimBLE.
class BleRelayTransport final : public hg::Transport {
 public:
  // Before PhoneLink::begin, so NimBLE's first sync finds the server ready to start.
  bool begin(PhoneLink& phone, hg::AudioEncoder* encoder, uint32_t mic_rate);
  void connect(const std::string& url, const std::string& subprotocol) override;
  bool send_text(std::string_view text) override;
  bool send_binary(const uint8_t* data, size_t len) override;
  void close() override;
  uint32_t generation() const { return gen_.load(); }
  // Drain payloads already in the queue before reporting a dropped close.
  bool take_lost() {
    uint32_t g = lost_.load();
    if (!g || events::pending() || !lost_.compare_exchange_strong(g, 0)) return false;
    return g == gen_.load();
  }
  bool session_open() const;
  std::string last_error() const;
  bool server_ready() const { return server_ready_.load(); }
  void on_sync();  // NimBLE host task
  void on_reset();
  void revoke();   // app task

 private:
  // NimBLE gives the phone credits for one SDU (SDU / MPS) and returns them only once
  // the SDU is in, so one SDU travels per round trip: 512 held the phone to ~6 KB/s.
  static constexpr uint16_t kSdu = 4096;
  struct Chunk {
    uint32_t epoch;  // the channel it was queued for (epoch_)
    uint8_t* data;
    size_t len;
  };
  class Locked;  // holds mutex_, and posts the events made under it once released
  static int on_l2cap(ble_l2cap_event* event, void* arg);
  static void on_pump(ble_npl_event* ev);
  static void on_tick(ble_npl_event* ev);
  bool enqueue(const uint8_t* data, size_t len, bool bulk);
  void pump();
  void drop_chunks();
  void drop_channel(ble_l2cap_chan* chan, const char* why);

  PhoneLink* phone_ = nullptr;
  hg::RelayLink* link_ = nullptr;  // made in begin(), never freed
  mutable std::mutex mutex_;
  std::vector<Event> pending_;  // under mutex_: RelayLink's events, posted after it is released
  QueueHandle_t tx_ = nullptr;
  std::atomic<ble_l2cap_chan*> chan_{nullptr};
  std::atomic<uint32_t> epoch_{0};  // bumped when a channel opens or closes
  std::atomic<uint16_t> peer_sdu_{kSdu};
  std::atomic<uint32_t> gen_{0};
  std::atomic<uint32_t> lost_{0};  // the generation whose session ended (0: none)
  std::atomic<bool> wanted_{false};
  std::atomic<bool> server_ready_{false};
  std::atomic<bool> blocked_{true};  // only a new trusted connect reopens transmission
  std::mutex send_mutex_;  // revoke waits for at most one in-flight NimBLE send
  std::string url_, subprotocol_;
  // NimBLE host task only.
  bool npl_ready_ = false;
  bool registered_ = false;  // our PSM may survive a host reset
  Chunk cur_{};  // being sent; data is null when there is none
  size_t at_ = 0;
  bool stalled_ = false;  // an SDU waits for credits; TX_UNSTALLED resumes
  uint32_t stalled_since_ms_ = 0;
  uint32_t nudged_ms_ = 0;  // host task: last keep-awake notify
  bool starved_ = false;  // waiting for a Bluetooth buffer or the channel to free up
  uint32_t starved_since_ms_ = 0;
  uint8_t* rx_ = nullptr;  // kSdu bytes, made in begin()
};

// While the phone carries the session and Wi-Fi is up: whether Hermes's host
// accepts a TCP connection over Wi-Fi again (port_link_probe.cpp). Polled from
// the app loop without waiting for DNS or TCP. A short-lived worker resolves
// host names. Only the resolver retry backoff survives pauses.
class WifiProbe {
 public:
  static constexpr uint32_t kEveryMs = 5000;
  static constexpr uint32_t kTimeoutMs = 3000;
  static constexpr uint32_t kLookupRetryMs = 30000;  // bound retries on an unhealthy resolver
  ~WifiProbe() { reset(); }
  void disarm(uint32_t now_ms, hg::LinkPolicy& policy);
  void tick(bool armed, uint32_t now_ms, const std::function<std::string()>& server_url, hg::LinkPolicy& policy);

 private:
  void finish(bool reached, uint32_t now_ms, hg::LinkPolicy& policy);
  void reset();
  bool armed_ = false, resolved_ = false, lookup_failed_ = false, discard_lookup_ = false;
  int sock_ = -1;
  uint32_t next_at_ = 0, started_ = 0, lookup_failed_at_ = 0;
  std::string url_;
  uint32_t ipv4_ = 0;  // network byte order
  uint16_t port_ = 0;
};

// The device's own Tailscale node (TailTiny, components/tailtiny), for a Hermes host
// that only listens on its tailnet address (docs/tailnet.md). Call everything from
// the app task. It reports to hg::App::on_tunnel; TailTiny's own tasks never call
// the app.
class TailnetLink {
 public:
  // The build has CONFIG_HG_TAILNET and the board BoardConfig::tailnet.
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
  const TouchInput* touch_input = nullptr;  // its counters for the report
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
