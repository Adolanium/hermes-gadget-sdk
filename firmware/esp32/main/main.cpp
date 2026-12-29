// Hermes Gadget firmware entry point: wires the ESP32 drivers to the portable
// core (hg::App) and runs the app loop on the main task.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h
#include "port_cardputer.hpp"
#include "port_sdlog.hpp"
#include "touch_trace.hpp"

#include <cstring>
#include <utility>
#include <vector>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "freertos/task.h"
#include "hg/link_policy.hpp"
#include "hg/link_transport.hpp"
#include "hg/touch.hpp"
#include "nvs_flash.h"
#include "sdkconfig.h"
#if CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B || CONFIG_HG_BOARD_CORES3
#include "hg/crypto.hpp"
#include "port_camera.hpp"
#endif
#if SOC_MIPI_DSI_SUPPORTED
#include "esp_ldo_regulator.h"
#endif

namespace {

const char* TAG = "hg.main";

#if SOC_MIPI_DSI_SUPPORTED
esp_ldo_channel_handle_t g_p4_vdd_io_ldo = nullptr;

bool enable_p4_vdd_io_rail() {
  esp_ldo_channel_config_t config{};
  config.chan_id = 4;
  config.voltage_mv = 3300;
  const esp_err_t err = esp_ldo_acquire_channel(&config, &g_p4_vdd_io_ldo);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "VDD_IO_5 LDO4 at 3300 mV failed: %s", esp_err_to_name(err));
    return false;
  }
  ESP_LOGI(TAG, "VDD_IO_5 enabled by LDO4 at 3300 mV");
  return true;
}
#endif

hgp::EspSystem g_system;
hgp::NvsStorage g_storage;
hgp::WsTransport g_transport;
hgp::SpiDisplay g_display;
#if CONFIG_HG_BOARD_CARDPUTER_ADV
hg::CardputerCompose g_compose(g_display);
hgp::CardputerKeyboard g_keyboard;
#endif
// The microphone object holds handles and no buffers, so the CYD uses it too:
// its PDM mic runs on I2S0, the one port with the PDM-to-PCM converter.
hgp::I2sMic g_mic;
#if !CONFIG_HG_BOARD_ESP32_CYD
// The CYD has no PSRAM: its 320x240 framebuffer takes all but a few KiB of
// internal RAM, so only the drivers a board profile can select are
// instantiated. Its own peripherals are wired in the CYD branch of app_main.
hgp::ParallelDisplay g_parallel;
hgp::RgbDisplay g_rgb;
hgp::AmoledDisplay g_amoled;
#if SOC_MIPI_DSI_SUPPORTED
hgp::DsiDisplay g_dsi;
hgp::P4I2sSpeaker g_p4_speaker;
hgp::Stc8Power g_stc8_power;
#endif
hgp::I2sSpeaker g_speaker;
hgp::CodecAudio g_codec;
hgp::CodecMic g_codec_mic;
hgp::CodecSpeaker g_codec_speaker;
hgp::OpusSpeakerDecoder g_opus;
hgp::TouchInput g_touch;
hgp::MotionInput g_motion;
hgp::AxpPower g_power;
hgp::Cw2017Power g_cw2017;
hgp::Bq27220Power g_bq27220;
hgp::LatchPower g_latch_power;
hgp::CoreS3Board g_cores3;
hgp::StickS3Board g_sticks3;
hgp::StopWatchBoard g_stopwatch;
hgp::PhoneLink g_phone;
hgp::TailnetLink g_tailnet;
hgp::BleRelayTransport g_relay;
#if CONFIG_HG_MIC_OPUS || (CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM > 0)
// Only with HG_MIC_OPUS, or where the relay can run (port_ble_relay.cpp's condition): the encoder
// links libopus's encoder, about 100 KB other builds can't spare. The app and the relay share it:
// the app encodes only on a direct connection.
hgp::OpusMicEncoder g_mic_opus;
hg::AudioEncoder* relay_encoder() { return &g_mic_opus; }
uint32_t relay_encode_max_us() { return g_mic_opus.max_encode_us(); }
#else
hg::AudioEncoder* relay_encoder() { return nullptr; }
uint32_t relay_encode_max_us() { return 0; }
#endif
hgp::WifiProbe g_probe;
hg::LinkPolicy g_policy;
hg::App* g_app = nullptr;
bool g_wifi_up = false;
std::string g_wifi_detail;
int g_net_reported = -1;  // what the app last heard: -1 nothing yet, 0 down, 1 up
std::string g_net_detail;  // ...and the detail with it
bool g_relay_ready = false;  // the relay and the phone link both started: the `link` setting applies
uint32_t g_relay_since = 0;

hg::LinkInputs link_inputs() {
  hg::LinkInputs in;
  in.wifi_up = g_wifi_up;
  in.direct_only = !g_app || !g_app->relay_allowed();
  in.phone_ready = g_relay.server_ready() && g_phone.ready();
  in.busy = g_app && g_app->link_busy();
  return in;
}

hg::LinkTransport g_link(g_transport, g_relay, g_policy, [] { return link_inputs(); }, [] { return g_system.now_ms(); });

// What the app hears as "the network": Wi-Fi, or a phone the link policy will
// relay through. Only changes reach the app: up or down, and while down a new
// detail ("Wi-Fi lost (reason ...)"), for the No-Network screen. Never "up"
// twice: that would start another reconnect.
void report_network(hg::App& app) {
  const hg::LinkInputs in = link_inputs();
  const bool up = g_policy.available(in, g_system.now_ms());
  if (up) {
    if (g_net_reported == 1) return;
    g_net_reported = 1;
    g_net_detail = in.wifi_up ? g_wifi_detail : std::string("phone");
    app.on_network(true, g_net_detail);
    return;
  }
  static const std::string kPhoneUnavailable = "phone unavailable";
  const std::string& detail = g_policy.effective_mode(in) == hg::LinkMode::Phone ? kPhoneUnavailable : g_wifi_detail;
  if (g_net_reported == 0 && detail == g_net_detail) return;  // compared in place: no copy per loop pass
  g_net_reported = 0;
  g_net_detail = detail;
  app.on_network(false, g_net_detail);
}

// The `link` setting, when the relay started; Wi-Fi only otherwise.
hg::LinkMode link_mode() {
  return g_relay_ready ? hg::parse_link_mode(g_storage.get("link").value_or("")) : hg::LinkMode::Wifi;
}

// A Wi-Fi session event the app should hear. On a board with the phone link,
// not while the phone carries the session: a late Wi-Fi close must not end it.
bool wifi_event_for_app() {
  return !(hgp::board_config().bluetooth && g_link.active() == hg::LinkPath::Phone && g_link.live());
}
#endif
hgp::Buttons g_buttons;
hgp::Wifi g_wifi;
hgp::SdLogger g_sdlog;
#if CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B
hgp::CameraCapture g_camera;
#endif
hgp::TimePort g_time;
hgp::EspUpdater g_updater;
hg::TouchGestures* g_gestures = nullptr;
hg::TouchTrace g_touch_trace;

// touch_cancel: which inputs act as CANCEL on touch boards.
//   both (default)  swipe down on the screen, and the PWR key
//   swipe           only the swipe;  pwr  only the PWR key
bool g_swipe_cancel = true;
bool g_key_cancel = true;

void apply_touch_cancel() {
  auto v = g_storage.get("touch_cancel");
  std::string mode = v ? *v : "both";
  g_swipe_cancel = mode != "pwr";
  g_key_cancel = mode != "swipe";
  if (g_gestures) g_gestures->set_swipe_cancel(g_swipe_cancel);
}

// The name a phone sees: the `name` setting, as hg::App uses it.
#if !CONFIG_HG_BOARD_ESP32_CYD  // the CYD has no Bluetooth phone link
std::string device_name() {
  auto v = g_storage.get("name");
  return v && !v->empty() ? *v : std::string(CONFIG_HG_DEFAULT_NAME);
}
#endif

void init_nvs() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
}

// Example device action: a plain status LED the agent can switch with "led.set".
void add_status_led(hg::App& app, int gpio) {
  if (gpio < 0) return;
  gpio_reset_pin(static_cast<gpio_num_t>(gpio));
  gpio_set_direction(static_cast<gpio_num_t>(gpio), GPIO_MODE_OUTPUT);
  hg::Action led;
  led.name = "led.set";
  led.description = "Turn the gadget's status LED on or off.";
  hg::json::Value props = hg::json::Value::object();
  hg::json::Value color = hg::json::Value::object();
  color.set("type", "string").set("description", "'off' turns it off; any other value turns it on");
  props.set("color", color);
  hg::json::Value required = hg::json::Value::array();
  required.push("color");
  led.params.set("type", "object").set("properties", props).set("required", required);
  led.handler = [gpio](const hg::json::Value& args, hg::json::Value& result, std::string& error) {
    const std::string& c = args["color"].as_string();
    if (c.empty()) {
      error = "color is required";
      return false;
    }
    bool on = c != "off";
    gpio_set_level(static_cast<gpio_num_t>(gpio), on ? 1 : 0);
    result.set("on", on);
    return true;
  };
  app.add_action(std::move(led));
}

#if CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B
void add_camera_action(hg::App& app, i2c_master_bus_handle_t sccb_bus) {
  hg::Action camera;
  camera.name = "camera.capture";
  camera.description = "Take a still photo with the attached OV5647 camera. The gateway saves it as a PNG and returns its path.";
  camera.params.set("type", "object").set("properties", hg::json::Value::object());
  camera.handler = [sccb_bus](const hg::json::Value&, hg::json::Value& result, std::string& error) {
    std::vector<uint8_t> pixels;
    uint16_t width = 0, height = 0;
    if (!g_camera.capture_rgb565(sccb_bus, pixels, width, height, error)) return false;
    if (pixels.size() > 640u * 512u * 2u) {
      error = "captured image exceeds the action-result limit";
      return false;
    }
    result.set("format", "rgb565le")
        .set("width", static_cast<unsigned>(width))
        .set("height", static_cast<unsigned>(height))
        .set("image_b64", hg::crypto::base64_encode(pixels.data(), pixels.size()));
    return true;
  };
  app.add_action(std::move(camera));
}
#elif CONFIG_HG_BOARD_CORES3
// The Camera HAL's start/stop bookkeeping. The pipeline starts on demand (the
// camera mode opening, or a capture) and stops when it leaves, or 60 s after
// the last capture — a feature most sessions won't use need not pay for PSRAM
// and sensor power the whole boot. A start that fails latches for the boot:
// the Camera item hides and captures report the latch.
static uint32_t camera_use_ms = 0;  // the last start or capture: the 60 s stop counts from it

static bool ensure_camera_run() {
  if (hgp::camera_hal_running()) return true;
  if (hgp::camera_hal_start_failed()) return false;
  if (!g_cores3.camera_power(true)) {
    // camera_power(true) puts the rails up before it pulses the expander, so a
    // mid-way failure can leave the ribbon powered: down as far as the bus
    // answers, then report the failed start either way.
    g_cores3.camera_power(false);
    g_cores3.camera_rails_off();
    return false;
  }
  if (!hgp::camera_hal_begin()) {
    // A start that got as far as powering up leaves the camera powered down.
    g_cores3.camera_power(false);
    g_cores3.camera_rails_off();
    return false;
  }
  camera_use_ms = xTaskGetTickCount();
  return true;
}

static void stop_camera() {
  hgp::camera_hal_stop();       // the driver's frame buffers go back to PSRAM
  g_cores3.camera_power(false); // the sensor is held in reset
  g_cores3.camera_rails_off();  // and the ribbon's supplies go off
}

void add_camera_action(hg::App& app, i2c_master_bus_handle_t sccb_bus) {
  static hgp::CameraCapture cores3_camera;
  hg::Action camera;
  camera.name = "camera.capture";
  camera.description = "Take a still photo with the GC0308 camera. The gateway saves it as a PNG and returns its path.";
  camera.params.set("type", "object").set("properties", hg::json::Value::object());
  camera.handler = [sccb_bus](const hg::json::Value&, hg::json::Value& result, std::string& error) {
    std::vector<uint8_t> pixels;
    uint16_t width = 0, height = 0;
    if (!hgp::camera_hal_running()) ensure_camera_run();
    if (!cores3_camera.capture_rgb565(sccb_bus, pixels, width, height, error)) return false;
    camera_use_ms = xTaskGetTickCount();  // a capture keeps the pipeline up for its 60 s
    if (pixels.size() > 640u * 512u * 2u) {
      error = "captured image exceeds the action-result limit";
      return false;
    }
    result.set("format", "rgb565le")
        .set("width", static_cast<unsigned>(width))
        .set("height", static_cast<unsigned>(height))
        .set("image_b64", hg::crypto::base64_encode(pixels.data(), pixels.size()));
    return true;
  };
  app.add_action(std::move(camera));
}
#endif

// A rail's soft start (PowerRail::ramp_ms): an 8-bit PWM at 100 kHz, well above the
// switch's gate RC, fades from off to on, then the pin goes back to a plain GPIO output
// held on. Timer 3 and the last channel are not used by any display backlight (the
// ESP32-C3 has six channels, the S3 eight). False when the LEDC driver refuses; the
// pin is then still a GPIO, held off.
bool ramp_rail_on(gpio_num_t pin, bool on_level, uint16_t ms) {
  constexpr ledc_mode_t kMode = LEDC_LOW_SPEED_MODE;
  constexpr ledc_timer_t kTimer = LEDC_TIMER_3;
  constexpr ledc_channel_t kChannel = static_cast<ledc_channel_t>(SOC_LEDC_CHANNEL_NUM - 1);
  constexpr uint32_t kFull = (1u << 8) - 1;
  const uint32_t off_duty = on_level ? 0 : kFull;
  const uint32_t on_duty = on_level ? kFull : 0;
  ledc_timer_config_t timer = {};
  timer.speed_mode = kMode;
  timer.duty_resolution = LEDC_TIMER_8_BIT;
  timer.timer_num = kTimer;
  timer.freq_hz = 100000;
  timer.clk_cfg = LEDC_AUTO_CLK;
  ledc_channel_config_t channel = {};
  channel.gpio_num = pin;
  channel.speed_mode = kMode;
  channel.channel = kChannel;
  channel.timer_sel = kTimer;
  channel.duty = off_duty;
  const bool configured = ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&channel) == ESP_OK;
  bool ok = false;
  if (configured) {
    // Another driver may already own the fade service; only remove it if it was installed here.
    const esp_err_t installed = ledc_fade_func_install(0);
    ok = (installed == ESP_OK || installed == ESP_ERR_INVALID_STATE) &&
         ledc_set_fade_with_time(kMode, kChannel, on_duty, ms) == ESP_OK &&
         ledc_fade_start(kMode, kChannel, LEDC_FADE_WAIT_DONE) == ESP_OK;
    if (installed == ESP_OK) ledc_fade_func_uninstall();
  }
  // On after a ramp, off after a refusal.
  const int level = (ok ? on_level : !on_level) ? 1 : 0;
  if (configured) ledc_stop(kMode, kChannel, static_cast<uint32_t>(level));
  // Level first, then the GPIO matrix output, so the switch never sees the opposite level.
  gpio_set_level(pin, level);
  gpio_config_t out = {};
  out.pin_bit_mask = 1ULL << pin;
  out.mode = GPIO_MODE_OUTPUT;
  gpio_config(&out);
  return ok;
}

// Supplies switched straight from a GPIO go on before anything talks to the
// parts behind them.
void power_rails_on(const hgp::BoardConfig& b) {
  bool any = false;
  for (const hgp::PowerRail& rail : b.power_rails) {
    if (rail.gpio < 0) continue;
    const auto pin = static_cast<gpio_num_t>(rail.gpio);
    gpio_reset_pin(pin);
    if (rail.ramp_ms) {
      // The reset pin floats with its pull-up, which holds an active-low rail off.
      gpio_set_level(pin, rail.on_level ? 0 : 1);
      if (!ramp_rail_on(pin, rail.on_level, rail.ramp_ms)) {
        // A rail left off would keep the panel and codec dark; switching it hard is the lesser risk.
        ESP_LOGW(TAG, "soft start of the GPIO %d rail failed; switching it on directly", rail.gpio);
        gpio_set_level(pin, rail.on_level ? 1 : 0);
      }
      any = true;
      continue;
    }
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    gpio_set_level(pin, rail.on_level ? 1 : 0);
    any = true;
  }
  // One tick more than the rounded-down count, so the wait is never shorter at 100 Hz.
  if (any && b.power_rails_settle_ms) vTaskDelay(pdMS_TO_TICKS(b.power_rails_settle_ms) + 1);
}

// Light sleep disables every GPIO it doesn't know about; these must keep their
// level so the panel, touch controller, amplifier and buses survive a doze.
void keep_pins_through_sleep(const hgp::BoardConfig& b) {
  // A latch-powered board must also keep its battery latch high, or light sleep cuts the supply.
  const int pins[] = {b.amoled.cs, b.amoled.sclk, b.amoled.d0, b.amoled.d1, b.amoled.d2, b.amoled.d3,
                      b.amoled.rst, b.lcd.cs, b.lcd.dc, b.lcd.rst, b.lcd.backlight, b.touch.rst,
                      b.touch.bus.sda, b.touch.bus.scl, b.codec.pa, b.i2c.sda, b.i2c.scl,
                      b.latch_power.enabled ? b.latch_power.enable : -1};
  for (int pin : pins)
    if (pin >= 0) gpio_sleep_sel_dis(static_cast<gpio_num_t>(pin));
  for (const hgp::PowerRail& rail : b.power_rails)
    if (rail.gpio >= 0) gpio_sleep_sel_dis(static_cast<gpio_num_t>(rail.gpio));
}

void dispatch(hg::App& app, hgp::Event& ev) {
  using hgp::EventType;
  const char* text = reinterpret_cast<const char*>(ev.data);
  // Frames from a connection the app has already abandoned are dropped.
  bool stale = ((ev.type == EventType::WsOpen || ev.type == EventType::WsText || ev.type == EventType::WsBinary ||
                 ev.type == EventType::WsClosed) &&
                ev.generation != g_transport.generation());
#if !CONFIG_HG_BOARD_ESP32_CYD
  stale = stale || ((ev.type == EventType::RelayOpen || ev.type == EventType::RelayText ||
                     ev.type == EventType::RelayBinary || ev.type == EventType::RelayClosed) &&
                    ev.generation != g_relay.generation());
  // Relay events matter only while the phone carries the session.
  stale = stale || ((ev.type == EventType::RelayOpen || ev.type == EventType::RelayText ||
                     ev.type == EventType::RelayBinary || ev.type == EventType::RelayClosed) &&
                    g_link.active() != hg::LinkPath::Phone);
  // Wi-Fi session events don't reach the app while the phone carries the session.
  stale = stale || ((ev.type == EventType::WsOpen || ev.type == EventType::WsText || ev.type == EventType::WsBinary ||
                     ev.type == EventType::WsClosed) &&
                    !wifi_event_for_app());
#endif
  if (stale) return;
  switch (ev.type) {
    case EventType::NetUp:
      if (!g_wifi.connected(app)) break;
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (hgp::board_config().bluetooth) {
        // A dropped disconnect must not carry TCP evidence or a spent
        // recovery trial to a new association. Ignore same-link renewals.
        static uint32_t association = 0;
        if (!g_wifi_up || association != ev.generation) {
          association = ev.generation;
          g_probe.disarm(g_system.now_ms(), g_policy);
          g_policy.wifi_changed(true, g_system.now_ms());
        }
        g_wifi_up = true;
        g_wifi_detail = text ? text : "";
        report_network(app);
      } else
#endif
        app.on_network(true, text ? text : "");
      g_time.set_network(true);
#if !CONFIG_HG_BOARD_ESP32_CYD
      g_tailnet.network_up();
#endif
      break;
    case EventType::NetDown:
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (hgp::board_config().bluetooth) {
        g_wifi_up = false;
        g_wifi_detail = text ? text : "";
        g_probe.disarm(g_system.now_ms(), g_policy);  // down and up can arrive between ticks
        g_policy.wifi_changed(false, g_system.now_ms());
        report_network(app);
      } else
#endif
        app.on_network(false, text ? text : "");
      g_time.set_network(false);
#if !CONFIG_HG_BOARD_ESP32_CYD
      g_tailnet.network_down();
#endif
      break;
    case EventType::WifiDisconnected:
      g_wifi.disconnected();
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (hgp::board_config().bluetooth) {
        g_wifi_up = false;
        g_wifi_detail = text ? text : "";
        g_probe.disarm(g_system.now_ms(), g_policy);  // down and up can arrive between ticks
        g_policy.wifi_changed(false, g_system.now_ms());
        report_network(app);
      } else
#endif
        app.on_network(false, text ? text : "");
      g_time.set_network(false);
#if !CONFIG_HG_BOARD_ESP32_CYD
      g_tailnet.network_down();
#endif
      break;
    case EventType::WifiStarted: g_wifi.reconfigure(); break;
    case EventType::WifiScanDone: g_wifi.scan_done(); break;
    case EventType::WifiProvision:
      if (ev.len == sizeof(hg::WifiCredentials)) g_wifi.provision(*reinterpret_cast<const hg::WifiCredentials*>(ev.data));
      break;
    case EventType::WsOpen:
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (g_link.active() == hg::LinkPath::Wifi) g_link.on_open();
#endif
      app.on_transport_open();
      break;
    case EventType::WsText:
      app.on_transport_text(std::string_view(text, ev.len));
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (g_link.active() == hg::LinkPath::Wifi && g_link.opened() && app.online()) g_policy.wifi_online();
#endif
      break;
    case EventType::WsBinary: app.on_transport_binary(ev.data, ev.len); break;
    case EventType::WsClosed:
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (g_link.active() == hg::LinkPath::Wifi) g_link.on_closed();
#endif
      app.on_transport_closed(text ? text : "closed");
      break;
    case EventType::Mic:
      app.on_mic_samples(reinterpret_cast<const int16_t*>(ev.data), ev.len / sizeof(int16_t));
      break;
    case EventType::Console: {
      const std::string_view cmd(text ? text : "", ev.len);
      if (ev.generation && !hgp::PhoneLink::allows_command(ev.generation))
        ev.console->answer("@error phone disconnected");
      else if (!ev.generation && (cmd == "diag touch" || cmd == "diag touch on" || cmd == "diag touch off")) {
        const auto now = g_system.now_ms();
        if (cmd == "diag touch on") g_touch_trace.start(now);
        if (cmd == "diag touch off") g_touch_trace.stop();
        auto report = g_touch_trace.report(now);
        if (g_touch_trace.active(now)) report += "\nspeaker_checks=" + std::to_string(app.speaker_checks());
        ev.console->answer(g_gestures ? report : "@error no touchscreen");
      } else {
        ev.console->answer(app.console(cmd, ev.generation == 0, ev.generation));
      }
      break;
    }
    case EventType::Touch:
      if (g_gestures && ev.len == sizeof(hgp::TouchSample)) {
        const auto* t = reinterpret_cast<const hgp::TouchSample*>(ev.data);
        const auto now = g_system.now_ms();
        if (g_touch_trace.active(now))
          g_touch_trace.sample(now, t->touching, t->x, t->y, app.settings_title_hit(t->x, t->y));
        g_gestures->update(t->touching, t->x, t->y, now);
      }
      break;
    case EventType::Key:
      if (ev.len == sizeof(hgp::KeySample)) {
        const bool pressed = reinterpret_cast<const hgp::KeySample*>(ev.data)->pressed;
        // Not CANCEL with `touch_cancel swipe`, but still a key that lights a dark screen
        // (DeviceProfile::wake_key): with touch_wake off it may be the only way back.
        if (g_key_cancel) app.on_button(hg::Button::Cancel, pressed);
        else if (pressed) app.wake_display();
      }
      break;
    case EventType::Encoder:
      if (ev.len == sizeof(hgp::EncoderSample)) {
        // A detent is a press and a release, so turning keeps scrolling after
        // the first detent wakes the screen.
        const auto* encoder = reinterpret_cast<const hgp::EncoderSample*>(ev.data);
        const hg::Button button = encoder->direction > 0 ? hg::Button::Up : hg::Button::Down;
        app.on_button(button, true);
        app.on_button(button, false);
      }
      break;
    case EventType::Phone:
      if (ev.len == sizeof(hgp::PhoneSample)) {
        const auto* phone = reinterpret_cast<const hgp::PhoneSample*>(ev.data);
        // A result can outlive the connection, but not the window that issued its passkey.
        if (phone->kind != hgp::PhoneSample::Kind::Status &&
            !hgp::PhoneLink::current_pairing(phone->window)) break;
        switch (phone->kind) {
          case hgp::PhoneSample::Kind::Passkey:
            if (hgp::PhoneLink::allows_command(ev.generation)) app.on_phone_passkey(phone->passkey);
            break;
          case hgp::PhoneSample::Kind::Paired: app.on_phone_paired(true); break;
          case hgp::PhoneSample::Kind::Failed: app.on_phone_paired(false); break;
          case hgp::PhoneSample::Kind::Status:
            if (phone->connected ? hgp::PhoneLink::allows_command(ev.generation)
                                 : hgp::PhoneLink::current_generation(ev.generation))
              app.on_phone_status(phone->paired, phone->connected);
            break;
        }
      }
      break;
    case EventType::TimeSynced:
      g_time.on_synced();  // writes the RTC from the now-set clock
      break;
#if !CONFIG_HG_BOARD_ESP32_CYD
    // Only while the phone carries the session: the checks above drop them otherwise.
    case EventType::RelayOpen:
      g_relay_since = g_system.now_ms();
      g_link.on_open();
      app.on_transport_open();
      break;
    case EventType::RelayText: app.on_transport_text(std::string_view(text, ev.len)); break;
    case EventType::RelayBinary: app.on_transport_binary(ev.data, ev.len); break;
    case EventType::RelayClosed:
      g_link.on_closed();
      app.on_transport_closed(text ? text : "relay closed");
      break;
#else
    case EventType::RelayOpen:
    case EventType::RelayText:
    case EventType::RelayBinary:
    case EventType::RelayClosed:
      break;  // the CYD has no phone relay
#endif
  }
}

}  // namespace

/** Initialize the selected board and serialize App, input and display work on this task. */
#if CONFIG_HG_BOARD_OPENGND_S1
namespace hgp { void opengnd_s1_start_supervisor(LatchPower& latch_power); }
#endif

extern "C" void app_main(void) {
  hgp::diag::begin();  // first, so `diag log` has the whole boot
  init_nvs();
  hgp::events::init();
  ESP_ERROR_CHECK(g_storage.begin() ? ESP_OK : ESP_FAIL);
  const hgp::BoardConfig& board = hgp::board_config();
  // SD log mirror: starts disabled and syncs to the stored sd_log setting
  // below (off by default), so no file appears until it is switched on.
  // Boards without a slot stay silent.
  g_sdlog.begin(board.sd, false);
  power_rails_on(board);
  // A board whose amplifier hangs off the chip's own DAC (the CYD's SC8002B on
  // GPIO26) gets three boot beeps: they show the amplifier and speaker work
  // before any reply is routed there (port_dac.cpp). Boards without a DAC
  // speaker do nothing. Blocks for about 0.6 s.
  if (board.speaker_dac >= 0) hgp::dac_beep(board.speaker_dac);
#if !CONFIG_HG_BOARD_ESP32_CYD
  // A PCA9535 that holds the supply (the SenseCAP Watcher's wheel powers it on only while
  // held) is latched now, before Wi-Fi start-up, not later with the other expanders.
  const bool early_levels = board.expander_levels.enabled && board.expander_levels.pca9535 &&
                            hgp::tca9554_levels_begin(hgp::i2c::bus(board.i2c), board.expander_levels);
  const bool latch_power = board.latch_power.enabled && g_latch_power.begin(board.latch_power);
  if (early_levels && board.expander_levels.power_hold) g_latch_power.board_power_off = [] { return hgp::expander_power_off(); };
#if CONFIG_HG_BOARD_OPENGND_S1
  hgp::opengnd_s1_start_supervisor(g_latch_power);
#endif
#endif
#if SOC_MIPI_DSI_SUPPORTED
  // The Tab5's C6 is unpowered until its expander switches it on: before Wi-Fi.
  const bool tab5_ready = !board.tab5 || hgp::tab5_begin(hgp::i2c::bus(board.i2c));
  if (!tab5_ready) ESP_LOGE(TAG, "Tab5 I/O expanders did not start: no Wi-Fi, display or speaker");
#else
  constexpr bool tab5_ready = true;
  (void)tab5_ready;
#endif
  const char* version = esp_app_get_description()->version;
  ESP_LOGI(TAG, "Hermes Gadget %s on %s", version, board.name);
#if CONFIG_SPIRAM
#if CONFIG_SPIRAM_MODE_OCT
  constexpr const char* kPsramMode = "octal";
#else
  constexpr const char* kPsramMode = "quad";
#endif
  if (!esp_psram_is_initialized()) {
    ESP_LOGE(TAG, "no PSRAM found: this firmware is built for a module with %s PSRAM, and the display may "
                  "not start without it (see the board's requirements in docs/hardware.md)",
             kPsramMode);
  }
#endif
#if CONFIG_PM_ENABLE
  // Boards that enable power management let the CPU drop to 80 MHz when idle;
  // drivers hold it up while they work. Light sleep only on boards that ask for
  // it, and then only while dozing: the app holds the chip awake otherwise
  // (EspSystem::enable_doze), so the display, touch, audio and USB keep working.
  esp_pm_config_t pm = {};
  pm.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
  pm.min_freq_mhz = 80;
  pm.light_sleep_enable = board.light_sleep && g_system.enable_doze();
  if (esp_pm_configure(&pm) != ESP_OK) ESP_LOGW(TAG, "power management unavailable; the CPU stays at full speed");
#endif
  g_updater.expect_board(board.name);
  g_updater.start();  // a new firmware on probation starts its clock now

  // Wi-Fi first: the radio is the entropy source for the device key. Without the Tab5's
  // expanders the C6 has no power: skip the radio so start-up still reaches the console.
  g_wifi.begin(g_storage, tab5_ready);

  hg::Hal hal;
  hal.system = &g_system;
#if !CONFIG_HG_BOARD_ESP32_CYD
  // Boards with the phone link send each session over Wi-Fi or the phone (LinkPolicy).
  hal.transport = hgp::board_config().bluetooth ? static_cast<hg::Transport*>(&g_link) : &g_transport;
#else
  hal.transport = &g_transport;
#endif
  hal.storage = &g_storage;
#if !CONFIG_HG_BOARD_ESP32_CYD
  if (latch_power) hal.power = &g_latch_power;
  if (latch_power && board.latch_power.usb_external_power)
    g_wifi.on_battery = [] { return g_latch_power.external_power() == std::optional<bool>(false); };
#endif
  if (g_updater.capacity()) hal.updater = &g_updater;
#if CONFIG_HG_BOARD_ESP32_CYD
  // The CYD's peripherals are the panel, the BOOT key and a PDM microphone on
  // the 4-pin header: no I2C bus, expander, codec, touch controller or PMIC to
  // bring up.
  if (board.lcd.enabled && g_display.begin(board.lcd, nullptr)) hal.display = &g_display;
  if (board.mic.enabled && g_mic.begin(board.mic)) {
    hal.mic = &g_mic;
  } else if (board.mic.enabled) {
    // The PDM mic's I2S0 DMA and task stack did not fit next to the reserved
    // framebuffer band: lower kCydFrameRows in port_display.cpp if this appears.
    ESP_LOGE(TAG, "microphone did not start: not enough internal RAM for its buffers");
  }
  // No I2C bus on this board; the timezone setting and network time still apply.
  g_time.begin(board.rtc, nullptr, g_storage);
  constexpr bool touch = false;
  constexpr bool imu = false;  // no I2C bus: no motion sensor to bring up
  hgp::diag::Parts parts;
  parts.display = hal.display ? g_display.controller_name() : "none";
  parts.mic = hal.mic == &g_mic ? (board.mic.pdm ? "pdm" : "i2s") : "none";
  parts.time = &g_time;
#else
  bool io_rail_ready = true;
#if SOC_MIPI_DSI_SUPPORTED
  if (board.lcd.bus.type == hgp::LcdBus::Type::Dsi) io_rail_ready = enable_p4_vdd_io_rail();
#endif
  // GPIO45/46 belong to VDD_IO_5 on the P4; acquire LDO4 before creating I2C0.
  i2c_master_bus_handle_t i2c_bus = io_rail_ready ? hgp::i2c::bus(board.i2c) : nullptr;
  const bool peripherals_ready = io_rail_ready && tab5_ready && (!board.cores3 || g_cores3.begin(i2c_bus)) &&
      (!board.sticks3 || g_sticks3.begin(i2c_bus)) &&
      (!board.stopwatch || g_stopwatch.begin(i2c_bus)) &&
      (!board.expander_reset.mask || hgp::tca9554_reset(i2c_bus, board.expander_reset)) &&
      (!board.expander_levels.enabled ||
       (board.expander_levels.pca9535 ? early_levels : hgp::tca9554_levels_begin(i2c_bus, board.expander_levels)));
  if (board.cores3 && peripherals_ready)
    g_display.board_backlight = [](uint8_t percent) { g_cores3.set_backlight(percent); };
  if (board.expander_levels.backlight && peripherals_ready)
    g_display.board_backlight = [](uint8_t percent) { hgp::tca9554_backlight(percent); };
  if (peripherals_ready && board.lcd.enabled) {
#if SOC_MIPI_DSI_SUPPORTED
    if (board.lcd.bus.type == hgp::LcdBus::Type::Dsi) {
      if (g_dsi.begin(board.lcd, board.lcd.dsi)) hal.display = &g_dsi;
    } else
#endif
    if (board.lcd.bus.type == hgp::LcdBus::Type::Rgb) {
      if (g_rgb.begin(board.lcd, i2c_bus)) hal.display = &g_rgb;
    } else if (board.lcd.bus.type == hgp::LcdBus::Type::I80) {
      if (g_parallel.begin(board.lcd, hgp::lcd_power_pin(board))) hal.display = &g_parallel;
    } else if (g_display.begin(board.lcd, i2c_bus)) {
      hal.display = &g_display;
    }
  } else if (board.amoled.enabled && g_amoled.begin(board.amoled)) {
    hal.display = &g_amoled;
  }
  if (board.mic.enabled && g_mic.begin(board.mic)) hal.mic = &g_mic;
#if SOC_MIPI_DSI_SUPPORTED
  if (board.p4_speaker.enabled) {
    if (g_p4_speaker.begin(board.speaker, board.p4_speaker)) hal.speaker = &g_p4_speaker;
  } else
#endif
  if (board.speaker.enabled && g_speaker.begin(board.speaker)) hal.speaker = &g_speaker;
#if CONFIG_HG_BOARD_CORES3
  // The CoreS3's GC0308: the camera HAL rides the panel once the display is up.
  // The pipeline starts on demand (the camera mode opening, or a capture) and
  // stops after, so the boot pays nothing for a feature most sessions skip.
  if (hal.display != nullptr) {
    hgp::camera_hal_set_display(hal.display);
    hal.camera = hgp::camera_hal();
  }
#endif
  if (board.axp2101 && g_power.begin(i2c_bus)) {
    hal.power = &g_power;
    if (board.axp_power_key) g_power.use_power_key();
    g_power.use_curves(board.battery_curve, board.battery_charge_curve);
    // Wi-Fi retries back off only on battery; unknown counts as plugged in.
    g_wifi.on_battery = [] { return g_power.external_power() == std::optional<bool>(false); };
  }
#if SOC_MIPI_DSI_SUPPORTED
  if (peripherals_ready && board.stc8_battery && g_stc8_power.begin(i2c_bus)) hal.power = &g_stc8_power;
#endif
  if (peripherals_ready && board.cw2017 && g_cw2017.begin(i2c_bus)) hal.power = &g_cw2017;
  if (peripherals_ready && board.bq27220 && g_bq27220.begin(i2c_bus)) {
    hal.power = &g_bq27220;
    g_wifi.on_battery = [] { return g_bq27220.external_power() == std::optional<bool>(false); };
  }
  if (board.sticks3 && peripherals_ready) {  // peripherals_ready includes g_sticks3.begin()
    hal.power = &g_sticks3;
    g_wifi.on_battery = [] { return g_sticks3.external_power() == std::optional<bool>(false); };
  }
  if (board.stopwatch && peripherals_ready) {  // peripherals_ready includes g_stopwatch.begin()
    hal.power = &g_stopwatch;
    g_stopwatch.use_curves(board.battery_curve, board.battery_charge_curve);
    g_wifi.on_battery = [] { return g_stopwatch.external_power() == std::optional<bool>(false); };
  }
  const bool audio_power = peripherals_ready && (!board.axp_audio_supply || g_power.enable_audio_supply());
  if (!audio_power) ESP_LOGE(TAG, "audio supply unavailable");
  if (board.sticks3) g_codec_speaker.board_pa = [](bool on) { g_sticks3.set_amplifier(on); };
  if (board.stopwatch) g_codec_speaker.board_pa = [](bool on) { g_stopwatch.set_amplifier(on); };
#if SOC_MIPI_DSI_SUPPORTED
  if (board.tab5) g_codec_speaker.board_pa = [](bool on) { hgp::tab5_set_amplifier(on); };
#endif
  if (board.codec.enabled && audio_power && g_codec.begin(board.codec, i2c_bus)) {
    if (g_codec_mic.begin(g_codec.in(), board.codec, g_codec.mic_link())) hal.mic = &g_codec_mic;
    g_codec_speaker.es8311_fade_ramp = board.codec.dac_fade_ramp && board.codec.speaker == hgp::SpeakerCodec::Es8311;
    g_codec_speaker.es8389 = board.codec.speaker == hgp::SpeakerCodec::Es8389;
    if (g_codec_speaker.begin(g_codec.out(), board.codec.stereo32, board.codec.speaker_pa ? board.codec.pa : -1, board.codec.sample_rate)) hal.speaker = &g_codec_speaker;
    // Light-sleep boards power the DAC down while dozing, if the mics don't share it.
    if (board.light_sleep && g_codec.mic_link().switchable) g_codec_speaker.allow_power_down(g_codec.out_format());
  }
  if (hal.speaker) hal.speaker_decoder = &g_opus;  // Opus replies when Hermes offers them
#if CONFIG_HG_MIC_OPUS
  if (hal.mic) hal.mic_encoder = &g_mic_opus;  // Opus recordings when Hermes takes them
#endif
  const bool imu = peripherals_ready && board.imu.enabled && g_motion.begin(board.imu, i2c_bus);
  g_time.begin(board.rtc, i2c_bus, g_storage);
  const bool touch = peripherals_ready && (board.touch.enabled || board.pwr_key.enabled || board.encoder.a >= 0) &&
                     g_touch.begin(board.touch, board.pwr_key, board.encoder,
                                   board.touch.bus.sda >= 0 ? hgp::i2c::touch_bus(board.touch.bus) : i2c_bus,
                                   board.pwr_key.bus.sda >= 0 ? hgp::i2c::bus(board.pwr_key.bus) : nullptr);

  hgp::diag::Parts parts;
#if SOC_MIPI_DSI_SUPPORTED
  if (hal.display == &g_dsi) {
    parts.display = g_dsi.controller_name();
  } else
#endif
  {
    parts.display = hal.display == &g_display ? g_display.controller_name()
                    : hal.display == &g_parallel ? "st7789-i80"
                    : hal.display == &g_rgb ? g_rgb.controller_name()
                    : hal.display == &g_amoled ? "co5300"
                                              : "none";
  }
  parts.mic = hal.mic == &g_codec_mic ? g_codec.mic_name()
              : hal.mic == &g_mic ? (board.mic.pdm ? "pdm" : "i2s") : "none";
#if SOC_MIPI_DSI_SUPPORTED
  if (hal.speaker == &g_p4_speaker) parts.speaker = "i2s";
  else
#endif
  parts.speaker = hal.speaker == &g_codec_speaker ?
      (board.codec.speaker == hgp::SpeakerCodec::Aw88298 ? "aw88298" :
       board.codec.speaker == hgp::SpeakerCodec::Es8388 ? "es8388" :
       board.codec.speaker == hgp::SpeakerCodec::Es8389 ? "es8389" : "es8311") :
      hal.speaker == &g_speaker ? "i2s" : "none";
  parts.touch = touch && g_touch.has_touch();
  parts.key = touch && g_touch.has_key();
  parts.touch_input = touch ? &g_touch : nullptr;
  parts.i2c = i2c_bus;
  parts.imu = imu ? g_motion.chip_name() : "none";
  parts.rtc = g_time.rtc_name();
  parts.motion = imu ? &g_motion : nullptr;
  parts.time = &g_time;
#endif
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  const bool keyboard = g_keyboard.begin(i2c_bus);
  if (hal.display == &g_display) hal.display = &g_compose;
  parts.key = keyboard;
#endif
  g_buttons.begin(board.buttons, board.buttons_adc);
  hgp::diag::set_parts(parts);
  hgp::diag::log_boot_summary();

  hg::DeviceProfile profile;
  profile.board = board.name;
  profile.firmware = version;
#if CONFIG_HG_FRAME_STATS
  profile.frame_stats = true;
#endif
  profile.frame_budget_us = CONFIG_HG_FRAME_BUDGET_US;
  profile.frame_log_ms = CONFIG_HG_FRAME_LOG_S * 1000u;
  profile.default_name = CONFIG_HG_DEFAULT_NAME;
#if CONFIG_SPIRAM
  profile.faces = esp_psram_is_initialized();
  // From PSRAM only, after the framebuffer: without room there, one-colour faces.
  if (profile.faces)
    profile.colour_face_alloc = [](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); };
  // The recording buffer (2 MB for 60 s at 16 kHz, 3 MB at 24 kHz, 6 MB at 48 kHz), PSRAM only, and only when
  // about 1 MB of PSRAM stays free after it (RecordingBuffer::leaves_headroom). Otherwise the board
  // streams as before, and a connection lost mid-recording ends the recording.
  if (esp_psram_is_initialized())
    profile.recording_alloc = [](size_t n) -> void* {
      const size_t free_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
      if (!hg::RecordingBuffer::leaves_headroom(free_bytes, n)) {
        ESP_LOGW(TAG, "recording buffer off: %u KB of PSRAM free, it needs %u KB and %u KB to spare",
                 static_cast<unsigned>(free_bytes / 1024), static_cast<unsigned>(n / 1024),
                 static_cast<unsigned>(hg::RecordingBuffer::kPsramHeadroom / 1024));
        return nullptr;
      }
      void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      ESP_LOGI(TAG, "recording buffer %s: %u KB of PSRAM, %u KB free before", p ? "on" : "off (allocation failed)",
               static_cast<unsigned>(n / 1024), static_cast<unsigned>(free_bytes / 1024));
      return p;
    };
#else
  profile.faces = false;
#endif
  profile.default_server_url = CONFIG_HG_DEFAULT_SERVER_URL;
  profile.default_access_token = CONFIG_HG_DEFAULT_ACCESS_TOKEN;
  const hgp::AdcButtonConfig& ladder = board.buttons_adc;
  profile.has_cancel_button = board.buttons.cancel >= 0 || touch ||
                              (ladder.enabled && ladder.cancel_long_press >= 0 && ladder.has_role(hgp::ButtonRole::Talk));
  profile.has_scroll_buttons = (board.buttons.up >= 0 && board.buttons.down >= 0) || board.encoder.a >= 0 ||
                               (ladder.enabled && ladder.has_role(hgp::ButtonRole::Up) &&
                                ladder.has_role(hgp::ButtonRole::Down));
  profile.wake_key = board.buttons.talk >= 0 || board.axp_power_key || board.pwr_key.enabled ||
                     (ladder.enabled && ladder.has_role(hgp::ButtonRole::Talk));
  profile.talk_key = board.buttons.talk >= 0 || (ladder.enabled && ladder.has_role(hgp::ButtonRole::Talk));
  profile.talk_label = board.talk_label;
  profile.cancel_label = board.cancel_label;
  profile.default_talk_mode = board.talk_mode_default;
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  profile.has_cancel_button = keyboard;
  profile.has_scroll_buttons = keyboard;
#endif
  if (touch && board.touch.enabled) {
    profile.touch_screen = true;
    profile.touch_ppi = board.touch.ppi;
#if CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_146
    profile.settings_to_rim = true;  // SPD2010 reported y=5 for a hold on the status dot.
#endif
    profile.extra_settings = {"touch_cancel"};
  }
  profile.extra_settings.push_back("timezone");  // the port keeps its own time
  profile.motion_sensor = imu;
#if !CONFIG_HG_BOARD_ESP32_CYD
  if (hal.mic == &g_codec_mic) {
    profile.mic_rate = board.codec.sample_rate;
    profile.vad_min_rms = board.codec.vad_min_rms;
    profile.drop_silent_recordings = board.codec.drop_silent_recordings;
  }
  if (hal.speaker == &g_codec_speaker) profile.speaker_rate = board.codec.sample_rate;
  profile.tailnet = hgp::TailnetLink::supported();
  profile.sd_log = board.sd.enabled;
#endif

#if CONFIG_HG_BOARD_ESP32_CYD || CONFIG_HG_BOARD_AI_PASSPORT
  // From the heap, so the early framebuffer can take the one large contiguous
  // block before this claims part of what is left of internal RAM.
  static hg::App& app = *new hg::App(hal, profile);
#else
  static hg::App app(hal, profile);
#endif
  static hg::TouchGestures gestures(app);
  if (profile.touch_screen) g_gestures = &gestures;
  apply_touch_cancel();
  add_status_led(app, board.status_led);
#if CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B || CONFIG_HG_BOARD_CORES3
  add_camera_action(app, i2c_bus);
#endif
  app.on_setting_changed = [](std::string_view key) {
    if (key == "wifi_ssid" || key == "wifi_pass") app.close_wifi_setup();
    if (key == "wifi_ssid" || key == "wifi_pass" || key == "wifi_nets") g_wifi.networks_changed();
    if (key == "touch_cancel") apply_touch_cancel();
    if (key == "clock") g_time.set_wanted(app.clock_enabled());
    if (key == "timezone") g_time.apply_timezone(g_storage);
#if !CONFIG_HG_BOARD_ESP32_CYD
    if (key == "touch_wake") g_touch.set_wakes(app.touch_wake());
    if (key == "sd_log") g_sdlog.set_enabled(app.sd_log());
    if (key == "name" && hgp::board_config().bluetooth) g_phone.set_name(device_name());
    if (key == "tailnet" || key == "ts_key") g_tailnet.settings_changed();
    if (key == "link") g_policy.set_mode(link_mode());
#endif
  };
#if !CONFIG_HG_BOARD_ESP32_CYD
  g_app = &app;
  if (board.bluetooth) app.phone_authorized = hgp::PhoneLink::allows_command;
  // Even if Bluetooth startup failed, reset must verify that bonds were erased.
  if (board.bluetooth) app.on_phone_forget = [] {
    const bool erased = g_phone.forget();
    if (g_link.live() && g_link.active() == hg::LinkPath::Phone) {
      g_link.close_for_reconnect();
      g_app->on_transport_closed("phone access revoked");
    }
    return erased;
  };
  // Keep probation on direct Wi-Fi even when the saved preference is
  // phone-only. Older rollback images cannot enforce pending bond decisions.
  bool phone_deferred = board.bluetooth && g_updater.pending_verify();
  auto start_phone = [&] {
    // NimBLE sync starts the channel server, so prepare the relay first.
    g_relay.begin(g_phone, relay_encoder(), profile.mic_rate);
    if (g_phone.begin(device_name())) {
      app.on_phone_pair = [] { return g_phone.open_pairing(); };
      app.on_phone_pair_close = [] { g_phone.close_pairing(); };
      g_relay_ready = g_relay.server_ready();
    }
    g_policy.set_mode(link_mode());
  };
  if (board.bluetooth && !phone_deferred) start_phone();
  if (board.bluetooth) {
    if (phone_deferred) g_policy.set_mode(hg::LinkMode::Wifi);
    // Always on a Bluetooth board, so status has `relay` even when Bluetooth failed.
    app.relay_status = [] {
      hg::json::Value v = hg::json::Value::object();
      const bool active = g_link.active() == hg::LinkPath::Phone && g_link.opened();
      v.set("link", hg::link_mode_name(g_policy.effective_mode(link_inputs())))
          .set("active", active)
          .set("since_ms", active ? static_cast<int64_t>(g_system.now_ms() - g_relay_since) : int64_t(0))
          .set("last_error", g_relay.last_error())
          .set("encode_max_us", static_cast<int64_t>(relay_encode_max_us()));
      return v;
    };
  }
  if (profile.tailnet) {
    g_tailnet.begin(app, device_name());
    app.on_tailnet_forget = [] { return g_tailnet.forget(); };
  }
#endif
  app.on_wifi_setup = [] { return g_wifi.start_setup(); };
  app.on_wifi_setup_close = [] { g_wifi.stop_setup(); };
  app.wifi_setup_closing = [] { return g_wifi.setup_closing(); };
  app.on_wifi_setup_ap = [] { return g_wifi.setup_ap(); };
  app.current_wifi = [] { return g_wifi.current(); };
  app.on_diag = [](hg::json::Value& report) {
    hgp::diag::report(report);
    report.set("ota", g_updater.describe());
#if !CONFIG_HG_BOARD_ESP32_CYD
    if (const auto ma = g_power.charge_current_ma()) report.set("charge_current_ma", static_cast<unsigned>(*ma));
    if (hgp::board_config().tailnet) g_tailnet.report(report);
#endif
  };
  app.recent_log = &hgp::diag::recent_log;
  app.on_log_level = [](const std::string& tag, const std::string& level) {
    static const esp_log_level_t kLevels[] = {ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO, ESP_LOG_DEBUG};
    static_assert(std::size(kLevels) == std::size(hg::App::kLogLevels));
    for (size_t i = 0; i < std::size(kLevels); ++i) {
      if (level != hg::App::kLogLevels[i]) continue;
      esp_log_level_set(tag.c_str(), kLevels[i]);
      ESP_LOGI(TAG, "log level of %s: %s", tag.c_str(), level.c_str());
      return true;
    }
    return false;
  };
  if (board.light_sleep) keep_pins_through_sleep(board);
#if !CONFIG_HG_BOARD_ESP32_CYD
  g_system.on_doze_start = [] { g_codec_speaker.power_down(); };
  hgp::EspSystem::on_sleep_held_change = [] { g_touch.nudge(); };
  g_system.on_doze_end = [] {
    g_touch.nudge();
    g_codec_speaker.power_up();
    g_wifi.retry_now();
  };
#endif
  app.begin(g_wifi.radio());  // console recovery may have skipped radio startup
  g_sdlog.set_enabled(app.sd_log());  // the stored setting wins over the default
#if !CONFIG_HG_BOARD_ESP32_CYD
  g_touch.set_wakes(app.touch_wake());
#endif
  g_time.set_wanted(app.clock_enabled());  // SNTP only while the clock face is on
  hgp::console::begin();

#if !CONFIG_HG_BOARD_ESP32_CYD
  TickType_t motion_at = 0;     // last motion poll (the loop runs at ~10 ms)
  uint32_t motion_samples = 0;  // the motion task's count at the last forwarded sample
#endif

  for (;;) {
    hgp::Event ev;
    // Block briefly for events, then run the core's timers and animations.
    // Dozing on a light-sleep board, the chip may sleep between events; input and
    // the network still wake it. Other boards keep the short wait.
    if (hgp::events::receive(ev, pdMS_TO_TICKS(board.light_sleep && app.dozing() ? hg::App::kDozeWaitMs : 10))) {
      do {
        dispatch(app, ev);
        hgp::events::release(ev);
      } while (hgp::events::receive(ev, 0));
    }
    // A loss whose WsClosed event was dropped; harmless if it was delivered too.
    if (g_transport.take_lost()) {
#if !CONFIG_HG_BOARD_ESP32_CYD
      if (g_link.active() == hg::LinkPath::Wifi) g_link.on_closed();
      if (wifi_event_for_app())
#endif
        app.on_transport_closed("disconnected");
    }
#if !CONFIG_HG_BOARD_ESP32_CYD
    // The same for the relay: a session end whose RelayClosed event was dropped.
    // Only the phone's session is the app's; the app ignores a second close.
    if (g_relay.take_lost() && g_link.active() == hg::LinkPath::Phone) {
      g_link.on_closed();
      app.on_transport_closed("relay closed");
    }
#endif
    g_transport.set_metering(app.in_turn());  // the uplink line, while recording, waiting or replying
    // Waiting would leave the device answering nothing until someone resets it.
    if (g_transport.stuck()) {
      ESP_LOGE(TAG, "the WebSocket send task is stuck; restarting");
      vTaskDelay(pdMS_TO_TICKS(100));  // let the log line out
      esp_restart();
    }
#if !CONFIG_HG_BOARD_ESP32_CYD
    if (board.bluetooth) {
      // NimBLE starts the channel server asynchronously and can reset it.
      const bool ready = g_relay.server_ready();
      if (ready != g_relay_ready) {
        g_relay_ready = ready;
        g_policy.set_mode(link_mode());
      }
      // The phone arriving, or Wi-Fi failing for 10 s, can change availability without an event.
      report_network(app);
      if (g_link.switch_if_wanted())
        app.on_transport_closed(g_link.active() == hg::LinkPath::Phone ? "leaving the phone for Wi-Fi" : "moving to the phone");
      // Only count reachability while idle. An active turn defers switching.
      g_probe.tick(g_policy.probe_allowed() && g_link.active() == hg::LinkPath::Phone && g_link.live() &&
                       g_wifi_up && !app.link_busy(),
                   g_system.now_ms(),
                   [] { return g_app ? g_app->server_url() : std::string(); }, g_policy);
    }
#endif
    g_buttons.poll(app);
#if CONFIG_HG_BOARD_CARDPUTER_ADV
    if (hal.display == &g_compose) g_keyboard.poll(app, g_compose);
#endif
    g_wifi.tick(app, g_system.now_ms());
#if !CONFIG_HG_BOARD_ESP32_CYD
    if (phone_deferred && !g_updater.pending_verify()) {
      phone_deferred = false;
      start_phone();
    }
    if (board.bluetooth && hgp::PhoneLink::take_pairing_interruption()) app.on_phone_paired(false);
    g_tailnet.tick(g_system.now_ms());
#endif
    if (g_gestures) {
      const auto now = g_system.now_ms();
      g_touch_trace.active(now);  // Clear expired coordinates even when the glass is idle.
      g_gestures->tick(now);
    }
    app.tick();
#if CONFIG_HG_BOARD_CORES3
    // The camera pipeline's lifecycle: start when the camera mode opens, stop
    // when it leaves, and stop 60 s after the last capture (the mode, when a
    // capture ran on its own). A start that fails closes the mode and hides
    // the Camera item for the rest of the boot.
    static bool camera_mode_was = false;
    const bool camera_mode_now = app.camera_open();
    if (camera_mode_now != camera_mode_was) {
      camera_mode_was = camera_mode_now;
      if (camera_mode_now) {
        ensure_camera_run();  // a failed start closes the mode below on the next pass
        if (!hgp::camera_hal_running()) app.close_camera();  // the item hides; the menu comes back
      } else {
        stop_camera();
      }
    } else if (!camera_mode_now && hgp::camera_hal_running() &&
               xTaskGetTickCount() - camera_use_ms >= pdMS_TO_TICKS(60000)) {
      stop_camera();
    }
#endif
#if !CONFIG_HG_BOARD_ESP32_CYD
    // The motion task keeps the latest sample; poll it about every 100 ms instead
    // of letting 10 Hz events fill the queue. Only new reads go to the app, so a
    // sensor that stops answering still goes stale there.
    if (imu && xTaskGetTickCount() - motion_at >= pdMS_TO_TICKS(100)) {
      motion_at = xTaskGetTickCount();
      const uint32_t n = g_motion.samples();
      if (n != motion_samples) {
        motion_samples = n;
        int16_t mx, my, mz;
        g_motion.latest(mx, my, mz);
        app.on_motion(mx, my, mz);
      }
    }
#endif
  }
}
