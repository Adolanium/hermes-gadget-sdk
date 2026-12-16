// Boot the BMGR board and serialize calls into the portable app on this task.
#include "port_bmgr.hpp"
#include "port_cardputer.hpp"
#if CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT
#include "port_sdlog.hpp"
#endif

#include <cstring>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_pm.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "hg/touch.hpp"
#include "nvs_flash.h"
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
#include "dev_gpio_ctrl.h"
#endif
#if HG_HAS_CUSTOM_HG_CAMERA
#include "hg/crypto.hpp"
#include "port_camera.hpp"
#endif

namespace {

constexpr const char* TAG = "hg.main";
hgp::EspSystem g_system;
hgp::NvsStorage g_storage;
hgp::WsTransport g_transport;
hgp::BmgrDisplay g_display;
hgp::BmgrTouch g_touch;
hgp::BmgrButtons g_buttons;
hgp::TimePort g_time;
hgp::EspUpdater g_updater;
#if CONFIG_ESP_BOARD_PERIPH_I2S_SUPPORT
hgp::I2sMic g_mic;
hgp::I2sSpeaker g_speaker;
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
hgp::CodecAudio g_codec;
hgp::CodecMic g_codec_mic;
hgp::CodecSpeaker g_codec_speaker;
#endif
#if HG_HAS_AUDIO_OUT
hgp::OpusSpeakerDecoder g_opus;
#endif
#if HG_HAS_CUSTOM_CARDPUTER_KBD
hg::CardputerCompose g_compose(g_display);
hgp::CardputerKeyboard g_keyboard;
#endif
#if HG_HAS_CUSTOM_IMU
hgp::MotionInput g_motion;
#endif
#if HG_HAS_CUSTOM_LATCH_POWER
hgp::LatchPower g_latch;
#endif
#if HG_HAS_CUSTOM_PMIC_AXP2101 || HG_HAS_CUSTOM_M5_CORES3
hgp::AxpPower g_axp;
#endif
#if HG_HAS_CUSTOM_M5_CORES3
hgp::CoreS3Board g_cores3;
#endif
#if HG_HAS_CUSTOM_M5_STICKS3
hgp::StickS3Board g_sticks3;
#endif
#if HG_HAS_CUSTOM_M5_STOPWATCH
hgp::StopWatchBoard g_stopwatch;
#endif
#if HG_HAS_CUSTOM_CW2017
hgp::Cw2017Power g_cw2017;
#endif
#if HG_HAS_CUSTOM_STC8_BATTERY
hgp::Stc8Power g_stc8;
#endif
#if CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT
hgp::SdLogger g_sdlog;
#endif
hgp::Wifi g_wifi;
hgp::PhoneLink g_phone;
hgp::TailnetLink g_tailnet;
hg::TouchGestures* g_gestures = nullptr;
bool g_key_cancel = true;

void apply_touch_cancel() {
  auto v = g_storage.get("touch_cancel");
  std::string mode = v ? *v : "both";
  g_key_cancel = mode != "swipe";
  if (g_gestures) g_gestures->set_swipe_cancel(mode != "pwr");
}

// The name a phone sees: the `name` setting, as hg::App uses it.
std::string device_name() {
  auto v = g_storage.get("name");
  return v && !v->empty() ? *v : std::string(CONFIG_HG_DEFAULT_NAME);
}

void init_nvs() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
}

// Example device action: a plain status LED the agent can switch with "led.set".
void add_status_led(hg::App& app) {
#if CONFIG_ESP_BOARD_DEV_GPIO_CTRL_SUPPORT
  if (!hgp::bmgr_has_device("status_led", "gpio_ctrl")) return;
  const auto* config = hgp::bmgr_config<dev_gpio_ctrl_config_t>("status_led");
  if (!config) return;
  const auto* pin = static_cast<const periph_gpio_handle_t*>(hgp::bmgr_device("status_led"));
  if (!pin) return;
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
  led.handler = [pin, active_level = config->active_level](const hg::json::Value& args, hg::json::Value& result,
                                                          std::string& error) {
    const std::string& c = args["color"].as_string();
    if (c.empty()) {
      error = "color is required";
      return false;
    }
    bool on = c != "off";
    if (gpio_set_level(pin->gpio_num, on ? active_level : !active_level) != ESP_OK) {
      error = "status LED unavailable";
      return false;
    }
    result.set("on", on);
    return true;
  };
  app.add_action(std::move(led));
#else
  (void)app;
#endif
}

#if HG_HAS_CUSTOM_HG_CAMERA && CONFIG_IDF_TARGET_ESP32P4
void add_camera_action(hg::App& app) {
  static hgp::CameraCapture p4_camera;
  hg::Action camera;
  camera.name = "camera.capture";
  camera.description = "Take a still photo with the attached OV5647 camera. The gateway saves it as a PNG and returns its path.";
  camera.params.set("type", "object").set("properties", hg::json::Value::object());
  camera.handler = [](const hg::json::Value&, hg::json::Value& result, std::string& error) {
    std::vector<uint8_t> pixels;
    uint16_t width = 0, height = 0;
    if (!p4_camera.capture_rgb565(pixels, width, height, error)) return false;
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
#elif HG_HAS_CUSTOM_HG_CAMERA && CONFIG_IDF_TARGET_ESP32S3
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

void add_camera_action(hg::App& app) {
  static hgp::CameraCapture cores3_camera;
  hg::Action camera;
  camera.name = "camera.capture";
  camera.description = "Take a still photo with the GC0308 camera. The gateway saves it as a PNG and returns its path.";
  camera.params.set("type", "object").set("properties", hg::json::Value::object());
  camera.handler = [](const hg::json::Value&, hg::json::Value& result, std::string& error) {
    std::vector<uint8_t> pixels;
    uint16_t width = 0, height = 0;
    if (!hgp::camera_hal_running()) ensure_camera_run();
    if (!cores3_camera.capture_rgb565(pixels, width, height, error)) return false;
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

bool begin_power(hg::Hal& hal) {
  bool power_key = false;
#if HG_HAS_CUSTOM_LATCH_POWER
  if (g_latch.begin()) {
    hal.power = &g_latch;
    power_key = g_latch.has_wake_key();
  }
#endif
#if HG_HAS_CUSTOM_PMIC_AXP2101 || HG_HAS_CUSTOM_M5_CORES3
  if (g_axp.begin()) {
    hal.power = &g_axp;
    power_key = g_axp.has_wake_key();
  }
#endif
#if HG_HAS_CUSTOM_M5_STICKS3
  if (g_sticks3.begin()) hal.power = &g_sticks3;
#endif
#if HG_HAS_CUSTOM_M5_STOPWATCH
  if (g_stopwatch.begin()) {
    hal.power = &g_stopwatch;
    power_key = true;
  }
#endif
#if HG_HAS_CUSTOM_STC8_BATTERY
  if (g_stc8.begin()) hal.power = &g_stc8;
#endif
#if HG_HAS_CUSTOM_CW2017
  if (g_cw2017.begin()) hal.power = &g_cw2017;
#endif
  if (hal.power)
    g_wifi.on_battery = [power = hal.power] { return power->external_power() == std::optional<bool>(false); };
  (void)hal;
  return power_key;
}

void begin_audio(hg::Hal& hal, hg::DeviceProfile& profile, hgp::diag::Parts& parts) {
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
  if (g_codec.begin()) {
#if CONFIG_HG_CODEC_RMNM_MICS
    constexpr bool rmnm = true;
#else
    constexpr bool rmnm = false;
#endif
    if (g_codec.in() && g_codec_mic.begin(g_codec.in(), rmnm, g_codec.mic_link())) {
      hal.mic = &g_codec_mic;
      parts.mic = g_codec.mic_name();
      profile.mic_rate = g_codec.rate();
    }
    const bool stereo32 = g_codec.out_format().bits_per_sample == 32;
    if (g_codec.out() && g_codec_speaker.begin(g_codec.out(), stereo32, g_codec.rate())) {
      hal.speaker = &g_codec_speaker;
      parts.speaker = g_codec.speaker_name();
      profile.speaker_rate = g_codec.rate();
#if CONFIG_HG_AUDIO_ALLOW_POWER_DOWN
      if (g_codec.in() != g_codec.out())
        g_codec_speaker.allow_power_down(g_codec.out_format());
#endif
    }
  }
#else
  (void)profile;
#endif
#if CONFIG_ESP_BOARD_PERIPH_I2S_SUPPORT
  if (!hal.mic && g_mic.init()) {
    hal.mic = &g_mic;
    parts.mic = g_mic.name();
  }
  if (!hal.speaker && g_speaker.init()) {
    hal.speaker = &g_speaker;
    parts.speaker = "i2s";
  }
#endif
#if HG_HAS_AUDIO_OUT
  if (hal.speaker) hal.speaker_decoder = &g_opus;
#endif
  (void)hal;
  (void)parts;
}

void dispatch(hg::App& app, hgp::Event& ev) {
  using hgp::EventType;
  const char* text = reinterpret_cast<const char*>(ev.data);
  // Frames from a connection the app has already abandoned are dropped.
  bool stale = (ev.type == EventType::WsOpen || ev.type == EventType::WsText || ev.type == EventType::WsBinary ||
                ev.type == EventType::WsClosed) &&
               ev.generation != g_transport.generation();
  if (stale) return;
  switch (ev.type) {
    case EventType::NetUp:
      g_wifi.connected(app);
      app.on_network(true, text ? text : "");
      g_time.set_network(true);
      g_tailnet.network_up();
      break;
    case EventType::NetDown:
      app.on_network(false, text ? text : "");
      g_time.set_network(false);
      g_tailnet.network_down();
      break;
    case EventType::WifiDisconnected:
      g_wifi.disconnected();
      app.on_network(false, text ? text : "");
      g_time.set_network(false);
      g_tailnet.network_down();
      break;
    case EventType::WifiStarted: g_wifi.reconfigure(); break;
    case EventType::WifiScanDone: g_wifi.scan_done(); break;
    case EventType::WifiProvision:
      if (ev.len == sizeof(hg::WifiCredentials)) g_wifi.provision(*reinterpret_cast<const hg::WifiCredentials*>(ev.data));
      break;
    case EventType::WsOpen: app.on_transport_open(); break;
    case EventType::WsText: app.on_transport_text(std::string_view(text, ev.len)); break;
    case EventType::WsBinary: app.on_transport_binary(ev.data, ev.len); break;
    case EventType::WsClosed: app.on_transport_closed(text ? text : "closed"); break;
    case EventType::Mic:
      app.on_mic_samples(reinterpret_cast<const int16_t*>(ev.data), ev.len / sizeof(int16_t));
      break;
    case EventType::Console: {
      const std::string_view command(text ? text : "", ev.len);
      ev.console->answer(app.console(command));
      break;
    }
    case EventType::Touch:
      if (g_gestures && ev.len == sizeof(hgp::TouchSample)) {
        const auto* t = reinterpret_cast<const hgp::TouchSample*>(ev.data);
        g_gestures->update(t->touching, t->x, t->y, g_system.now_ms());
      }
      break;
    case EventType::Phone:
      if (ev.len == sizeof(hgp::PhoneSample)) {
        const auto* phone = reinterpret_cast<const hgp::PhoneSample*>(ev.data);
        switch (phone->kind) {
          case hgp::PhoneSample::Kind::Passkey: app.on_phone_passkey(phone->passkey); break;
          case hgp::PhoneSample::Kind::Paired: app.on_phone_paired(true); break;
          case hgp::PhoneSample::Kind::Failed: app.on_phone_paired(false); break;
          case hgp::PhoneSample::Kind::Status: app.on_phone_status(phone->paired, phone->connected); break;
        }
      }
      break;
    case EventType::TimeSynced:
      g_time.on_synced();  // writes the RTC from the now-set clock
      break;
  }
}

}  // namespace

extern "C" void app_main(void) {
  ESP_ERROR_CHECK(esp_board_manager_prepare());
  g_display.reserve_framebuffer();
  hgp::diag::begin();
#if CONFIG_ESP_BOARD_PERIPH_LDO_SUPPORT
  // The DSI boards can also use a separate LDO for the I2C and SDMMC pin bank.
  if (esp_board_manager_check_name("ldo_io")) hgp::bmgr_periph<void>("ldo_io");
#endif
  hgp::bmgr_expander_begin();
  init_nvs();
  hgp::events::init();
  ESP_ERROR_CHECK(g_storage.begin() ? ESP_OK : ESP_FAIL);

  const char* version = esp_app_get_description()->version;
  ESP_LOGI(TAG, "Hermes Gadget %s on %s", version, hgp::board_name());
  g_updater.expect_board(hgp::board_name());
  g_updater.start();

  hg::Hal hal;
  hal.system = &g_system;
  hal.transport = &g_transport;
  hal.storage = &g_storage;
  if (g_updater.capacity()) hal.updater = &g_updater;
  const bool power_key = begin_power(hal);
#if HG_HAS_CUSTOM_DAC_SPEAKER
  hgp::dac_beep();
#endif
#if HG_HAS_CUSTOM_M5_CORES3
  const bool cores3_ready = g_cores3.begin();
#endif
  if (g_display.begin()) hal.display = &g_display;
  const bool touch = hal.display && g_touch.begin(g_display.info());
  g_buttons.begin(power_key);
#if HG_HAS_CUSTOM_M5_CORES3
  if (hal.display && cores3_ready) {
    hgp::camera_hal_set_display(hal.display);
    hal.camera = hgp::camera_hal();
  }
#endif
#if HG_HAS_CUSTOM_CARDPUTER_KBD
  const bool keyboard = g_keyboard.begin();
  if (hal.display) hal.display = &g_compose;
#else
  constexpr bool keyboard = false;
#endif

  hg::DeviceProfile profile;
  profile.board = hgp::board_name();
  profile.firmware = version;
  profile.default_name = CONFIG_HG_DEFAULT_NAME;
  profile.default_server_url = CONFIG_HG_DEFAULT_SERVER_URL;
  profile.default_access_token = CONFIG_HG_DEFAULT_ACCESS_TOKEN;
  profile.frame_budget_us = CONFIG_HG_FRAME_BUDGET_US;
  profile.frame_log_ms = CONFIG_HG_FRAME_LOG_S * 1000u;
#if CONFIG_HG_FRAME_STATS
  profile.frame_stats = true;
#endif
  profile.talk_key = false;
  profile.has_cancel_button = false;
#if CONFIG_HG_TALK_KEY
  profile.talk_key = g_buttons.has_talk() || keyboard;
#endif
#if CONFIG_HG_WAKE_KEY
  profile.wake_key = g_buttons.has_wake_key() || keyboard || power_key;
#endif
#if CONFIG_HG_HAS_CANCEL_BUTTON
  profile.has_cancel_button = touch || g_buttons.has_cancel() || keyboard || power_key;
#endif
#if CONFIG_HG_HAS_SCROLL_BUTTONS
  profile.has_scroll_buttons = g_buttons.has_scroll() || keyboard;
#endif
  profile.talk_label = CONFIG_HG_TALK_LABEL;
  profile.cancel_label = CONFIG_HG_CANCEL_LABEL;
#if CONFIG_HG_TALK_MODE_TAP
  profile.default_talk_mode = "tap";
#endif
  profile.touch_screen = touch;
  profile.touch_ppi = touch ? CONFIG_HG_TOUCH_PPI : 0;
  if (touch) profile.extra_settings.push_back("touch_cancel");
  profile.extra_settings.push_back("timezone");
  profile.tailnet = hgp::TailnetLink::supported();
  profile.vad_min_rms = CONFIG_HG_VAD_MIN_RMS;
#if CONFIG_HG_DROP_SILENT_RECORDINGS
  profile.drop_silent_recordings = true;
#endif
#if CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT && CONFIG_HG_SD_LOG_ENABLE
  profile.sd_log = hgp::bmgr_has_device("fs_sdcard", "fs_fat");
  if (profile.sd_log) g_sdlog.begin(false);
#endif

  hgp::diag::Parts parts;
  parts.display = g_display.controller_name();
  parts.touch = touch;
  parts.touch_input = touch ? &g_touch : nullptr;
  parts.key = g_buttons.has_wake_key() || g_buttons.has_cancel() || keyboard || power_key;
  begin_audio(hal, profile, parts);
#if HG_HAS_CUSTOM_IMU
  profile.motion_sensor = g_motion.begin();
  if (profile.motion_sensor) {
    parts.imu = g_motion.chip_name();
    parts.motion = &g_motion;
  }
#endif
  g_time.begin(g_storage);
  parts.time = &g_time;
  parts.rtc = g_time.rtc_name();
#if CONFIG_ESP_BOARD_PERIPH_I2C_SUPPORT
  void* i2c = nullptr;
  const char* bus = esp_board_manager_check_name("i2c_master") ? "i2c_master" : g_touch.i2c_name();
  if (bus && esp_board_periph_get_handle(bus, &i2c) == ESP_OK)
    parts.i2c = static_cast<i2c_master_bus_handle_t>(i2c);
#endif
  hgp::diag::set_parts(parts);
  hgp::diag::log_boot_summary();

  profile.faces = false;
#if CONFIG_SPIRAM
  profile.faces = esp_psram_is_initialized();
  if (profile.faces) {
    profile.colour_face_alloc = [](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); };
    profile.recording_alloc = [](size_t n) -> void* {
      if (!hg::RecordingBuffer::leaves_headroom(heap_caps_get_free_size(MALLOC_CAP_SPIRAM), n)) return nullptr;
      return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    };
  } else {
    ESP_LOGW(TAG, "PSRAM unavailable; faces and the recording buffer stay off");
  }
#endif

#if CONFIG_PM_ENABLE
  esp_pm_config_t pm{};
  pm.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
  pm.min_freq_mhz = 80;
#if CONFIG_HG_LIGHT_SLEEP
  hgp::bmgr_keep_sleep_pins();
  pm.light_sleep_enable = g_system.enable_doze();
#endif
  if (esp_pm_configure(&pm) != ESP_OK) ESP_LOGW(TAG, "power management unavailable");
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
  if (hal.speaker == &g_codec_speaker) g_system.on_doze_start = [] { g_codec_speaker.power_down(); };
#endif
  hgp::EspSystem::on_sleep_held_change = [] { g_touch.nudge(); };
  g_system.on_doze_end = [speaker = hal.speaker] {
    g_touch.nudge();
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    if (speaker == &g_codec_speaker) g_codec_speaker.power_up();
#endif
    (void)speaker;
    g_wifi.retry_now();
  };

  // Start Wi-Fi before App::begin uses the radio entropy for the device key.
  g_wifi.begin(g_storage);
  // Allocate the app after reserving the contiguous LCD buffer on small chips.
  static auto& app = *new hg::App(hal, profile);
  static hg::TouchGestures gestures(app);
  if (touch) g_gestures = &gestures;
  apply_touch_cancel();
  add_status_led(app);
#if HG_HAS_CUSTOM_HG_CAMERA
  add_camera_action(app);
#endif

  app.on_setting_changed = [](std::string_view key) {
    if (key == "wifi_ssid" || key == "wifi_pass") app.close_wifi_setup();
    if (key == "wifi_ssid" || key == "wifi_pass" || key == "wifi_nets") g_wifi.networks_changed();
    if (key == "touch_cancel") apply_touch_cancel();
    if (key == "touch_wake") g_touch.set_wakes(app.touch_wake());
    if (key == "clock") g_time.set_wanted(app.clock_enabled());
    if (key == "timezone") g_time.apply_timezone(g_storage);
#if CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT
    if (key == "sd_log") g_sdlog.set_enabled(app.sd_log());
#endif
#if CONFIG_BT_NIMBLE_ENABLED
    if (key == "name") g_phone.set_name(device_name());
#endif
    if (key == "tailnet" || key == "ts_key") g_tailnet.settings_changed();
  };
#if CONFIG_BT_NIMBLE_ENABLED
  if (g_phone.begin(device_name())) {
    app.on_phone_pair = [] { return g_phone.open_pairing(); };
    app.on_phone_pair_close = [] { g_phone.close_pairing(); };
    app.on_phone_forget = [] { g_phone.forget(); };
  }
#endif
  if (profile.tailnet) {
    g_tailnet.begin(app, device_name());
    app.on_tailnet_forget = [] { return g_tailnet.forget(); };
  }
  app.on_wifi_setup = [] { return g_wifi.start_setup(); };
  app.on_wifi_setup_close = [] { g_wifi.stop_setup(); };
  app.on_wifi_setup_ap = [] { return g_wifi.setup_ap(); };
  app.current_wifi = [] { return g_wifi.current(); };
  app.on_diag = [](hg::json::Value& report) {
    hgp::diag::report(report);
    report.set("ota", g_updater.describe());
    if (g_display.framebuffer()) {
      const auto lcd = g_display.info();
      report.set("display_size", hg::json::Value::object().set("width", lcd.width).set("height", lcd.height));
    }
#if HG_HAS_CUSTOM_PMIC_AXP2101 || HG_HAS_CUSTOM_M5_CORES3
    if (const auto ma = g_axp.charge_current_ma()) report.set("charge_current_ma", static_cast<unsigned>(*ma));
#endif
    if (hgp::TailnetLink::supported()) g_tailnet.report(report);
  };
  app.recent_log = &hgp::diag::recent_log;
  app.on_log_level = [](const std::string& tag, const std::string& level) {
    static constexpr esp_log_level_t kLevels[] = {ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO, ESP_LOG_DEBUG};
    static_assert(std::size(kLevels) == std::size(hg::App::kLogLevels));
    for (size_t i = 0; i < std::size(kLevels); ++i) {
      if (level != hg::App::kLogLevels[i]) continue;
      esp_log_level_set(tag.c_str(), kLevels[i]);
      ESP_LOGI(TAG, "log level of %s is now %s", tag.c_str(), level.c_str());
      return true;
    }
    return false;
  };

  app.begin();
#if CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT
  g_sdlog.set_enabled(app.sd_log());
#endif
  g_touch.set_wakes(app.touch_wake());
  g_time.set_wanted(app.clock_enabled());
  hgp::console::begin();

#if HG_HAS_CUSTOM_IMU
  TickType_t motion_at = 0;
  uint32_t motion_samples = 0;
#endif
  for (;;) {
    hgp::Event ev;
#if CONFIG_HG_LIGHT_SLEEP
    const uint32_t wait_ms = app.dozing() ? hg::App::kDozeWaitMs : 10;
#else
    constexpr uint32_t wait_ms = 10;
#endif
    if (hgp::events::receive(ev, pdMS_TO_TICKS(wait_ms))) {
      do {
        dispatch(app, ev);
        hgp::events::release(ev);
      } while (hgp::events::receive(ev, 0));
    }
    if (g_transport.take_lost()) app.on_transport_closed("disconnected");
    g_transport.set_metering(app.in_turn());
    if (g_transport.stuck()) {
      ESP_LOGE(TAG, "the WebSocket send task is stuck; restarting");
      vTaskDelay(pdMS_TO_TICKS(100));
      esp_restart();
    }
    g_buttons.poll(app, g_key_cancel);
#if HG_HAS_CUSTOM_CARDPUTER_KBD
    if (hal.display == &g_compose) g_keyboard.poll(app, g_compose);
#endif
    g_wifi.tick(app, g_system.now_ms());
    g_tailnet.tick(g_system.now_ms());
    if (g_gestures) g_gestures->tick(g_system.now_ms());
    app.tick();
#if HG_HAS_CUSTOM_HG_CAMERA && CONFIG_IDF_TARGET_ESP32S3
    if (cores3_ready) {
      static bool was_open = false;
      const bool open = app.camera_open();
      if (open != was_open) {
        was_open = open;
        if (!open) stop_camera();
        else if (!ensure_camera_run()) app.close_camera();
      } else if (!open && hgp::camera_hal_running() && xTaskGetTickCount() - camera_use_ms >= pdMS_TO_TICKS(60000)) {
        stop_camera();
      }
    }
#endif
#if HG_HAS_CUSTOM_IMU
    if (profile.motion_sensor && xTaskGetTickCount() - motion_at >= pdMS_TO_TICKS(100)) {
      motion_at = xTaskGetTickCount();
      const uint32_t count = g_motion.samples();
      if (count != motion_samples) {
        motion_samples = count;
        int16_t x, y, z;
        g_motion.latest(x, y, z);
        app.on_motion(x, y, z);
      }
    }
#endif
  }
}
