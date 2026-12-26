#include "hg/app.hpp"
#include "hg/console_args.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "hg/crypto.hpp"
#include "hg/font.hpp"
#include "hg/protocol.hpp"
#include "hg/setup.hpp"
#include "hg/wifi_networks.hpp"

namespace hg {
namespace {

// `v` when it is a whole number in [lo, hi], else -1. The range is checked on the double, before any
// cast: a cast of one out of int64_t's range is undefined.
int64_t whole_in(const json::Value& v, int64_t lo, int64_t hi) {
  const double d = v.as_number(-1);
  if (!(d >= static_cast<double>(lo) && d <= static_cast<double>(hi))) return -1;
  const auto n = static_cast<int64_t>(d);
  return static_cast<double>(n) == d ? n : -1;
}

// A face.start band, [first row, rows], into `out`; absent leaves it with no rows. False when it is not
// two whole numbers inside a px-row face.
bool band_in(const json::Value& v, int px, mascot::Band& out) {
  if (v.is_null()) return true;
  const auto& e = v.elements();
  if (e.size() != 2) return false;
  const int64_t y = whole_in(e[0], 0, px - 1);
  const int64_t rows = y < 0 ? -1 : whole_in(e[1], 1, px - y);
  if (rows < 0) return false;
  out.y = static_cast<uint16_t>(y);
  out.rows = static_cast<uint16_t>(rows);
  return true;
}

constexpr uint32_t kBootScreenMs = 800;
// How long ago `since` was, at `t`; 0 when `since` is later. tick() reads the clock once, and
// a stamp it takes later in the same tick with now() (connect_now() setting phase_since_)
// can be a few milliseconds past `t`: unsigned, that difference wrapped to ~49 days and fired
// the timeout at once, so a connection was closed as it opened ("connect timeout") and the
// device waited out a backoff before the next try.
uint32_t elapsed(uint32_t t, uint32_t since) {
  return static_cast<int32_t>(t - since) > 0 ? t - since : 0;
}

constexpr uint32_t kConnectTimeoutMs = 10000;
constexpr uint32_t kHandshakeTimeoutMs = 10000;
constexpr uint32_t kStableSessionMs = 30000;
constexpr uint32_t kMinUtteranceMs = 350;
constexpr uint32_t kThinkingTimeoutMs = 180000;  // no word from Hermes after a request
constexpr uint32_t kTurnTimeoutMs = 30 * 60000;   // ...once its turn.start says it is working
constexpr uint32_t kSettleAfterReplyMs = 6000;
constexpr uint32_t kNewSessionHoldMs = 2000;  // hold CANCEL this long to start a new session
constexpr uint32_t kNewSessionHintMs = 600;   // ...and show the countdown after this long
constexpr uint32_t kPromptArmMs = 600;        // presses this soon after a question appears don't answer it
constexpr uint32_t kPageLineMs = 1000;        // long text: reading time per line before the next page
constexpr uint32_t kManualScrollPauseMs = 15000;  // UP/DOWN pauses automatic paging this long
constexpr uint8_t kCaptionLines = 3;          // detail lines on pairing, setup and card screens
constexpr uint8_t kPromptLines = 4;           // ...and on a question (the renderer drops lines on small screens)
constexpr uint32_t kFrameMs = 100;
constexpr uint32_t kSensorIntervalMs = 2000;
constexpr uint32_t kDefaultCardMs = 15000;
constexpr int kCardVersion = 1;          // the structured card this firmware draws (caps.card)
constexpr size_t kCardMaxItems = 12;     // list rows kept from one card
constexpr int kChoiceVersion = 1;        // the choice message this firmware answers (caps.choice)
constexpr size_t kChoiceMaxOptions = 6;  // answers kept from one choice
// Bytes a code of version 1..12 holds at the encoder's error correction (medium, byte mode).
constexpr uint16_t kQrBytes[qr::kMaxVersion] = {14, 26, 42, 62, 84, 106, 122, 152, 180, 213, 251, 287};
constexpr int kDashboardVersion = 2;    // the newest dashboard message this firmware draws: 2 adds widgets
constexpr size_t kDashMaxEach = 12;     // sessions, and tiles, kept from one dashboard message
constexpr size_t kWidgetMax = 8;        // widgets kept from one dashboard message
constexpr size_t kWidgetItems = 4;      // lines of a list widget
constexpr size_t kWidgetText = 64;      // characters kept of each widget text: more than any screen's line
// Microphone audio goes in 40 ms frames whatever the port delivers (the codec boards hand
// over 13 ms at a time): each frame is a WebSocket message, a TLS record and a queue slot, so
// three times as many small ones cost the uplink, and fill the send queue three times sooner.
constexpr uint32_t kMicFrameMs = 40;
constexpr size_t kOtaAckBytes = 16 * 1024;  // a firmware update acknowledges every 16 KB written
constexpr uint32_t kOtaIdleMs = 30000;      // ...and is abandoned when no data comes for this long
constexpr uint32_t kOtaRestartMs = 1000;    // time for ota.done to leave before the restart
constexpr uint32_t kBackoffMs[] = {1000, 2000, 4000, 8000, 15000, 30000};
constexpr size_t kBackoffSteps = sizeof(kBackoffMs) / sizeof(kBackoffMs[0]);

const char* const kSettingKeys[] = {"name", "server", "token", "talk_mode", "volume", "brightness", "screen_timeout", "battery_display", "battery_estimate", "language", "wifi_ssid", "wifi_pass",
                                    "face_down_sleep", "clock", "time_format", "touch_wake", "battery_alert", "battery_alert_sound", "charging_notice", "charging_sound", "charged_notice", "charged_sound", "double_home", "wake_talk", "touch_talk", "profile_grid", "wifi_deep_sleep", "animation", "sd_log", "link"};

// NVS limits storage keys to 15 characters; keep the public setting name unchanged.
std::string_view setting_storage_key(std::string_view key) {
  return key == "battery_estimate"      ? std::string_view("batt_estimate")
         : key == "battery_alert_sound" ? std::string_view("batt_alert_snd")
                                        : key;
}

// The `battery_alert` setting: "off", or up to three distinct percentages from
// 1 to 50 separated by commas ("10,5"). Fills `out` highest first, zeros after; false when invalid.
bool parse_battery_alert(std::string_view value, uint8_t* out) {
  constexpr int kMax = 3;
  uint8_t levels[kMax] = {};
  int count = 0;
  if (value != "off") {
    size_t start = 0;
    while (true) {
      const size_t comma = value.find(',', start);
      const std::string_view part = value.substr(start, comma == std::string_view::npos ? value.size() - start : comma - start);
      if (part.empty() || part.size() > 2 || part.find_first_not_of("0123456789") != std::string_view::npos || count == kMax)
        return false;
      const int level = std::atoi(std::string(part).c_str());
      if (level < 1 || level > 50) return false;
      for (int i = 0; i < count; ++i)
        if (levels[i] == level) return false;
      levels[count++] = static_cast<uint8_t>(level);
      if (comma == std::string_view::npos) break;
      start = comma + 1;
    }
    std::sort(levels, levels + count, [](uint8_t a, uint8_t b) { return a > b; });
  }
  if (out) std::copy(levels, levels + kMax, out);
  return true;
}

bool is_secret(std::string_view key) { return key == "token" || key == "wifi_pass" || key == "ts_key"; }

// Settings a board with DeviceProfile::tailnet adds (docs/tailnet.md).
const char* const kTailnetKeys[] = {"tailnet", "ts_key"};

// " en es ... auto": the `language` setting's values.
std::string language_codes() {
  std::string out;
  for (size_t i = 0; i < i18n::kLangCount; ++i)
    if (i18n::offered(static_cast<i18n::Lang>(i))) out += std::string(" ") + i18n::info(static_cast<i18n::Lang>(i)).code;
  return out + " auto";
}

// The language Hermes names in `welcome` (its own ids: "es", "pt-br", "zh-hant"), as one this firmware
// has: the id itself, else its primary subtag ("es-mx" -> "es"). None when it has neither.
std::optional<i18n::Lang> hermes_language(std::string_view id) {
  std::string lowered(id);
  for (char& c : lowered) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (c == '_') c = '-';
  }
  if (auto exact = i18n::parse(lowered)) return exact;
  const size_t dash = lowered.find('-');
  return dash == std::string::npos ? std::nullopt : i18n::parse(std::string_view(lowered).substr(0, dash));
}

std::string trim(std::string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return std::string(s.substr(a, b - a));
}

// Compares MACs without leaking where they first differ.
bool same_secret(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  unsigned diff = 0;
  for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

// The clock face's time: 24-hour HH:MM, or 12-hour H:MM (midnight is 12), with no AM/PM.
std::string clock_time_text(const WallTime& w, bool h24) {
  char buf[8];  // room for any two uint8_t fields: the ESP-IDF compiler checks the worst case
  if (h24) std::snprintf(buf, sizeof buf, "%02u:%02u", unsigned(w.hour), unsigned(w.minute));
  else std::snprintf(buf, sizeof buf, "%u:%02u", unsigned(w.hour % 12 ? w.hour % 12 : 12), unsigned(w.minute));
  return buf;
}

std::string lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

// The last two lines of `text` wrapped to `cols`, blank lines skipped.
std::string latest_lines(const std::string& text, int cols) {
  std::vector<std::string> lines = wrap_text(text, cols);
  lines.erase(std::remove(lines.begin(), lines.end(), std::string()), lines.end());
  if (lines.size() > 2) lines.erase(lines.begin(), lines.end() - 2);
  return lines.empty() ? std::string() : lines.size() == 1 ? lines[0] : lines[0] + "\n" + lines[1];
}

}  // namespace

const App::Route App::kRoutes[] = {
    {"challenge", &App::h_challenge},     {"welcome", &App::h_welcome},
    {"pairing", &App::h_pairing},         {"paired", &App::h_paired},
    {"unpaired", &App::h_unpaired},       {"turn.start", &App::h_turn_start},
    {"turn.end", &App::h_turn_end},       {"status", &App::h_status},
    {"reply.delta", &App::h_reply_delta}, {"reply", &App::h_reply},
    {"audio.start", &App::h_audio_start}, {"audio.end", &App::h_audio_end},
    {"audio.abort", &App::h_audio_abort}, {"display", &App::h_display},
    {"image.start", &App::h_image_start}, {"image.end", &App::h_image_end},
    {"action", &App::h_action},           {"ping", &App::h_ping},
    {"notice", &App::h_notice},           {"error", &App::h_error},
    {"transcript", &App::h_transcript},   {"prompt", &App::h_prompt},
    {"prompt.close", &App::h_prompt_close}, {"ota.offer", &App::h_ota_offer},
    {"choice", &App::h_choice},           {"choice.close", &App::h_choice_close},
    {"interpret", &App::h_interpret},
    {"ota.begin", &App::h_ota_begin},     {"ota.end", &App::h_ota_end},
    {"ota.abort", &App::h_ota_abort},     {"dashboard", &App::h_dashboard},
    {"profile", &App::h_profile},         {"profiles", &App::h_profiles},
    {"face", &App::h_face},
    {"face.start", &App::h_face_start},   {"face.end", &App::h_face_end},
    {"face.thumb", &App::h_face_thumb},   {"face.thumb.start", &App::h_face_thumb_start},
    {"face.thumb.end", &App::h_face_thumb_end}, {"diag", &App::h_diag},
    {"wifi", &App::h_wifi},               {"wifi.edit", &App::h_wifi_edit},
};

App::App(Hal& hal, DeviceProfile profile) : hal_(hal), profile_(std::move(profile)) {}

void App::log(LogLevel level, std::string_view msg) {
  if (hal_.system) hal_.system->log(level, msg);
}

std::string App::setting(std::string_view key, std::string_view fallback) const {
  if (hal_.storage) {
    if (auto v = WifiNetworks::read_setting(*hal_.storage, setting_storage_key(key))) return *v;
  }
  return std::string(fallback);
}

void App::load_settings() {
  name_ = setting("name", profile_.default_name);
  server_url_ = setting("server", profile_.default_server_url);
  access_token_ = setting("token", profile_.default_access_token);
  talk_mode_ = setting("talk_mode", profile_.default_talk_mode) == "tap" ? TalkMode::Tap : TalkMode::Hold;
  int vol = std::atoi(setting("volume", "70").c_str());
  volume_ = static_cast<uint8_t>(std::max(0, std::min(100, vol)));
  if (hal_.speaker) hal_.speaker->set_volume(volume_);
  brightness_ = static_cast<uint8_t>(std::max(5, std::min(100, std::atoi(setting("brightness", "100").c_str()))));
  // The panel level itself is applied once, below, after the sleep flags clear.
  screen_timeout_ms_ = static_cast<uint32_t>(std::max(0, std::min(3600, std::atoi(setting("screen_timeout", "0").c_str())))) * 1000;
  const std::string indicator = setting("battery_display", "off");
  battery_display_ = indicator == "icon" ? BatteryIndicator::Icon
                       : indicator == "percentage" ? BatteryIndicator::Percentage
                       : indicator == "both" ? BatteryIndicator::Both : BatteryIndicator::Off;
  battery_estimate_enabled_ = setting("battery_estimate", "off") == "liion";
  {
    // "10,5": the levels, highest first. A changed list starts the discharge afresh.
    static_assert(kBatteryAlertLevels == 3, "parse_battery_alert fills three levels");
    uint8_t levels[kBatteryAlertLevels] = {};
    parse_battery_alert(setting("battery_alert", "off"), levels);
    if (!std::equal(levels, levels + kBatteryAlertLevels, battery_alert_levels_)) {
      std::copy(levels, levels + kBatteryAlertLevels, battery_alert_levels_);
      battery_alert_spent_ = 0;
      if (battery_alert_) dismiss_battery_alert();
    }
  }
  battery_alert_sound_ = setting("battery_alert_sound", "on") != "off";
  charging_notice_enabled_ = setting("charging_notice", "on") != "off";
  charging_sound_ = setting("charging_sound", "off") == "on";
  charged_notice_enabled_ = setting("charged_notice", "on") != "off";
  charged_sound_ = setting("charged_sound", "off") == "on";  // off: a charge often ends at night
  const std::string language = setting("language", "en");
  lang_auto_ = language == "auto";
  lang_ = lang_auto_ ? hermes_lang_.value_or(i18n::Lang::En) : i18n::parse(language).value_or(i18n::Lang::En);
  face_down_sleep_ = setting("face_down_sleep", "off") == "on";
  touch_wake_ = !profile_.wake_key || setting("touch_wake", "on") != "off";
  double_home_ = setting("double_home", "on") != "off";
  wake_talk_ = setting("wake_talk", "off") == "on";
  touch_talk_ = !profile_.talk_key || setting("touch_talk", "on") != "off";
  wifi_deep_sleep_ = setting("wifi_deep_sleep", "on") != "off";
  animation_ = setting("animation", "on") != "off";
  sd_log_ = setting("sd_log", "off") == "on";
  {
    const int grid = std::atoi(setting("profile_grid", "9").c_str());
    profile_grid_ = static_cast<uint8_t>(grid == 4 || grid == 6 || grid == 16 ? grid : 9);
  }
  clock_after_ms_ = static_cast<uint32_t>(std::max(0, std::min(3600, std::atoi(setting("clock", "0").c_str())))) * 1000;
  clock_24h_ = setting("time_format", "24h") != "12h";
  tailnet_on_ = profile_.tailnet && setting("tailnet", "off") == "on";
  tailnet_key_ = profile_.tailnet ? setting("ts_key") : std::string();
  if (face_down_) return;  // a face-down screen stays dark until the gadget is turned over
  activity_at_ = now();
  display_dimmed_ = display_sleeping_ = false;
  clock_showing_ = false;  // a setting change is activity: the clock starts its rest again
  apply_backlight();
}

void App::add_action(Action action) {
  for (auto& a : actions_) {
    if (a.name == action.name) {
      a = std::move(action);
      return;
    }
  }
  actions_.push_back(std::move(action));
}

void App::begin(bool entropy_ready) {
  // Device key: generated once, persisted, never leaves the device after enrollment.
  std::string stored = setting("device_key");
  if (stored.empty() || !crypto::base64_decode(stored, key_) || key_.size() != 32) {
    key_.clear();  // a failed decode may have left a partial key
    if (entropy_ready) {
      key_.assign(32, 0);
      hal_.system->random_bytes(key_.data(), key_.size());
      if (hal_.storage && !hal_.storage->set("device_key", crypto::base64_encode(key_.data(), key_.size())))
        log(LogLevel::Error, "could not save the device key: this identity lasts until the next restart");
      log(LogLevel::Info, "generated a new device key");
    } else {
      log(LogLevel::Warn, "device key deferred until a restart with entropy available");
    }
  }
  device_id_ = key_.empty() ? std::string() : proto::device_id_for_key(key_.data(), key_.size());
  if (hal_.storage && !WifiNetworks::recover(*hal_.storage))
    log(LogLevel::Warn, "Wi-Fi settings recovery pending; keeping the previous configuration");
  load_settings();
  agent_profile_ = setting("profile", "default");  // shown until Hermes confirms it; not a console setting

  if (hal_.speaker) {
    Action vol;
    vol.name = "speaker.volume";
    vol.description = "Set the device speaker volume.";
    vol.params = json::Value::object();
    json::Value props = json::Value::object();
    json::Value pct = json::Value::object();
    pct.set("type", "integer").set("minimum", 0).set("maximum", 100).set("description", "Volume percent");
    props.set("percent", pct);
    json::Value req = json::Value::array();
    req.push("percent");
    vol.params.set("type", "object").set("properties", props).set("required", req);
    vol.handler = [this](const json::Value& args, json::Value& result, std::string& error) {
      if (!args["percent"].is_number()) {
        error = "percent is required";
        return false;
      }
      int p = static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(100, args["percent"].as_int())));
      volume_ = static_cast<uint8_t>(p);
      hal_.speaker->set_volume(volume_);
      if (hal_.storage && !hal_.storage->set("volume", std::to_string(p))) log(LogLevel::Warn, "could not save volume");
      result.set("percent", p);
      return true;
    };
    add_action(std::move(vol));
  }
  if (hal_.display && hal_.display->info().has_backlight) {
    Action bl;
    bl.name = "screen.brightness";
    bl.description = "Set the screen backlight brightness.";
    json::Value props = json::Value::object();
    json::Value pct = json::Value::object();
    pct.set("type", "integer").set("minimum", 5).set("maximum", 100).set("description", "Brightness percent");
    props.set("percent", pct);
    json::Value req = json::Value::array();
    req.push("percent");
    bl.params.set("type", "object").set("properties", props).set("required", req);
    bl.handler = [this](const json::Value& args, json::Value& result, std::string& error) {
      if (!args["percent"].is_number()) {
        error = "percent is required";
        return false;
      }
      int p = static_cast<int>(std::max<int64_t>(5, std::min<int64_t>(100, args["percent"].as_int())));
      brightness_ = static_cast<uint8_t>(p);
      // Face down, the level is only stored: the turn-over (wake_display) applies it.
      // A dimmed or timed-out screen keeps its level too; the wake applies the new one.
      if (!face_down_) apply_backlight();
      if (hal_.storage && !hal_.storage->set("brightness", std::to_string(p))) log(LogLevel::Warn, "could not save brightness");
      result.set("percent", p);
      return true;
    };
    add_action(std::move(bl));
  }
  if (hal_.display) {
    Action lang;
    lang.name = "screen.language";
    lang.description = "Set the language of the device's own screen text (menus, hints, status), "
                       "or auto to follow Hermes's language. Replies are not affected.";
    json::Value props = json::Value::object();
    json::Value code = json::Value::object();
    json::Value codes = json::Value::array();
    for (size_t i = 0; i < i18n::kLangCount; ++i)
      if (i18n::offered(static_cast<i18n::Lang>(i))) codes.push(i18n::info(static_cast<i18n::Lang>(i)).code);
    codes.push("auto");
    code.set("type", "string").set("enum", codes).set("description", "Language code");
    props.set("language", code);
    json::Value req = json::Value::array();
    req.push("language");
    lang.params.set("type", "object").set("properties", props).set("required", req);
    lang.handler = [this](const json::Value& args, json::Value& result, std::string& error) {
      const std::string code = args["language"].is_string() ? args["language"].as_string() : std::string();
      if (code != "auto" && !i18n::parse(code)) {
        error = "language must be one of:" + language_codes();
        return false;
      }
      const std::string reply = console("set language " + code);
      if (reply.rfind("@ok", 0) != 0) {
        error = reply.size() > 7 ? reply.substr(7) : "could not save the language";
        return false;
      }
      result.set("language", code);
      return true;
    };
    add_action(std::move(lang));
  }

  add_timer_actions();  // timer.start/status/cancel, beside the built-in actions
  add_face_actions();   // face.set
  if (hal_.display) ui_ = std::make_unique<Ui>(*hal_.display);
  if (ui_ && profile_.faces && profile_.colour_face_alloc && !colour_) {
    const int px = std::min(256, ui_->face_px());
    const size_t row = static_cast<size_t>(px) * 2;
    // The picture and half as many rows again for its bands; else the picture alone, which stays still.
    colour_.reset(static_cast<uint16_t*>(profile_.colour_face_alloc(row * static_cast<size_t>(px + px / 2))));
    colour_bands_ = colour_ ? px / 2 : 0;
    if (!colour_) colour_.reset(static_cast<uint16_t*>(profile_.colour_face_alloc(row * static_cast<size_t>(px))));
    colour_px_ = colour_ ? px : 0;
    if (!colour_) log(LogLevel::Warn, "no room for a colour face: one-colour faces only");
  }
  if (profile_.recording_alloc && !rec_.ready()) {
    // Which way it went, at start-up: a report shows whether a lost connection keeps a recording.
    const size_t bytes = RecordingBuffer::bytes_for(kMaxUtteranceMs, profile_.mic_rate);
    if (rec_.reserve(profile_.recording_alloc, bytes))
      log(LogLevel::Info, "recording buffer on: " + std::to_string(bytes / 1024) +
                              " KB, a lost connection keeps the recording");
    else
      log(LogLevel::Warn, "no room for the recording buffer: a lost connection ends a recording");
  }
  if (ui_ && profile_.touch_screen)  // about 7 mm: 7 * ppi / 25.4, rounded up
    ui_->set_touch_px((70 * (profile_.touch_ppi ? profile_.touch_ppi : DeviceProfile::kDefaultTouchPpi) + 253) / 254);
  // Thumbnails for the profile grid, with colour faces: the largest icon the grid draws, at most 128 px,
  // else smaller ones while there is no room (1 MB for 32 at 128 px).
  if (ui_ && colour_px_ && has_profile_grid() && !thumbs_) {
    // Each try is three quarters of the last; the last try is kMinThumbPx itself, never skipped.
    for (int px = ui_->profile_thumb_px(kMaxThumbPx); px >= kMinThumbPx && !thumbs_;
         px = px == kMinThumbPx ? 0 : std::max(kMinThumbPx, px * 3 / 4)) {
      thumbs_.reset(static_cast<uint16_t*>(
          profile_.colour_face_alloc(kMaxProfiles * static_cast<size_t>(px) * static_cast<size_t>(px) * 2)));
      thumb_px_ = thumbs_ ? px : 0;
    }
    thumb_slots_.assign(thumbs_ ? kMaxProfiles : 0, Thumb{});
    if (!thumbs_) log(LogLevel::Warn, "no room for profile thumbnails: the grid shows initials");
  }
  if (profile_.frame_stats) set_frame_stats(true);
  phase_ = Phase::Boot;
  phase_since_ = now();
  boot_until_ = now() + kBootScreenMs;
  update_model();
  char buf[96];
  std::snprintf(buf, sizeof(buf), "device %s ready (board %s, fw %s)",
                device_id_.empty() ? "(no key)" : device_id_.c_str(), profile_.board.c_str(), profile_.firmware.c_str());
  log(LogLevel::Info, buf);
}

std::string App::next_id(char prefix) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%c%lu", prefix, static_cast<unsigned long>(++id_counter_));
  return buf;
}

// --------------------------------------------------------------------------
// Connection lifecycle

void App::on_network(bool up, std::string_view detail) {
  if (!up && network_up_)
    log(LogLevel::Warn, "network down: " + std::string(detail.empty() ? "no detail" : detail) + " (" + activity() + ")");
  network_up_ = up;
  network_detail_ = std::string(detail);
  if (!up) {
    // Only a connection (or a connect in flight) the network took with it: after the WebSocket
    // reported its loss, the session already ended, and a second close would count it twice.
    if (transport_active_ &&
        (phase_ == Phase::Connecting || phase_ == Phase::Handshake || phase_ == Phase::Online)) {
      hal_.transport->close();
      // The port's words ("Wi-Fi lost (reason 200 beacon timeout, rssi -78)") stay in the close
      // history: network_detail_ is replaced once the network is back.
      drop_session(detail.empty() ? std::string_view("network lost") : detail);
    }
    if (phase_ != Phase::Boot) {
      phase_ = Phase::NoNetwork;
      phase_since_ = now();
    }
    reconnect_pending_ = false;
  } else if (phase_ == Phase::NoNetwork) {
    reconnect_pending_ = true;
    reconnect_at_ = now();
  }
  update_model();
}

void App::on_tunnel(bool up, std::string_view detail) {
  const bool was_up = tunnel_up_;
  tunnel_up_ = up;
  tunnel_detail_ = std::string(detail);
  if (!tailnet_wanted()) return;
  if (up && !was_up) {
    log(LogLevel::Info, "tailnet up");
    if (reconnect_pending_) reconnect_at_ = now();  // the wait was for the tunnel, not the backoff
  } else if (!up && was_up) {
    log(LogLevel::Warn, std::string("tailnet down: ") + tunnel_detail_);
    if (transport_active_) {
      hal_.transport->close();
      drop_session("tailnet lost");
    }
  }
  update_model();
}

// `tailnet` or `ts_key` changed: a session that went the wrong way starts again.
void App::tailnet_reconfigured() {
  if (transport_active_) {
    hal_.transport->close_for_reconnect();
    drop_session("reconfigured");
  }
  backoff_ = 0;
  reconnect_pending_ = network_up_;
  reconnect_at_ = now();
}

void App::connect_now() {
  reconnect_pending_ = false;
  if (key_.empty() || server_url_.empty()) {
    fatal_ = key_.empty() ? "No device key" : "No Hermes server configured";
    phase_ = Phase::NoNetwork;
    update_model();
    return;
  }
  fatal_.clear();
  ++attempts_;
  transport_active_ = true;
  phase_ = Phase::Connecting;
  phase_since_ = now();
  log(LogLevel::Info, std::string("connecting to ") + server_url_);
  hal_.transport->connect(server_url_, proto::kSubprotocol);
  update_model();
}

void App::schedule_reconnect() {
  if (online_since_ && now() - online_since_ >= kStableSessionMs) backoff_ = 0;
  uint32_t delay = kBackoffMs[std::min<size_t>(static_cast<size_t>(backoff_), kBackoffSteps - 1)];
  if (backoff_ < static_cast<int>(kBackoffSteps) - 1) ++backoff_;
  reconnect_at_ = now() + delay;
  reconnect_pending_ = network_up_;
}

// What the device was doing, for the log and `diag` when a connection ends.
const char* App::activity() const {
  if (mode_ == Mode::Listening) return "recording";
  if (rec_on_) return "sending a recording";
  if (mode_ == Mode::Thinking) return "waiting for a reply";
  if (mode_ == Mode::Responding) return "replying";
  return "idle";
}

void App::drop_session(std::string_view reason) {
  last_close_ = std::string(reason);
  // Every end of a session, whoever noticed it: the transport, a timeout or the network.
  ++closes_total_;
  if (closes_.size() >= kCloseHistory) closes_.erase(closes_.begin());
  closes_.push_back({now(), last_close_, activity()});
  log(LogLevel::Warn, "connection closed: " + last_close_ + " (" + activity() + ")");
  if (ota_busy()) {
    if (ota_ == Ota::Receiving) hal_.updater->abort();
    ota_reset();
    log(LogLevel::Warn, "firmware update abandoned: the connection dropped");
  }
  // A buffered recording outlives the connection: recording goes on (or, finished, waits),
  // and all of it goes again once the device is back online (resend_recording).
  const bool keep = rec_on_ && (mode_ == Mode::Listening || mode_ == Mode::Thinking);
  if (keep) {
    if (rec_live_) ++rec_stats_.held;  // once per loss, not per failed reconnect
    rec_live_ = false;
    rec_.rewind();
    // The wait starts once, when a finished recording is first held; a reconnect that fails
    // again doesn't extend it.
    if (rec_done_ && !rec_deadline_) {
      rec_deadline_ = true;
      rec_wait_until_ = now() + kRecordingWaitMs;
    }
    log(LogLevel::Warn, std::string("connection lost during a recording; ") +
                            (rec_done_ ? "it waits to be sent again" : "still recording") + ", " +
                            std::to_string(rec_.size() / 2 * 1000 / profile_.mic_rate) + " ms held");
  } else {
    if (rec_on_) discard_recording();
  if (mode_ == Mode::Listening) {
    if (hal_.mic) hal_.mic->stop();
    // A recording the loss cut short is the last recording diag reports; the part frame
    // still being built never went, so it counts as lost.
    if (!mic_pending_.empty()) ++mic_unsent_;
    mic_pending_.clear();
    rec_stats_.any = true;
    rec_stats_.last_ms = now() - mode_since_;
    rec_stats_.last_unsent = mic_unsent_;
    }
  }
  stop_playback();
  if (!keep) mode_ = Mode::Idle;
  overlay_ = Overlay::None;
  image_stream_ = -1;
  face_in_.reset();  // a colour face cut short; a whole one stays for the welcome to keep
  // What the dashboard showed is stale now; the next connection sends it afresh.
  dashboard_ready_ = false;
  clear_choice();  // the agent's tool stops waiting when the connection drops
  dash_rows_.clear();
  widgets_.clear();
  profile_pending_.clear();
  clear_prompt();
  transport_active_ = false;
  if (keep) backoff_ = 0;  // a recording is waiting: the first retry is the soonest
  schedule_reconnect();
  online_since_ = 0;
  phase_ = network_up_ ? Phase::Connecting : Phase::NoNetwork;
  phase_since_ = now();
}

void App::on_transport_open() {
  if (!transport_active_ || phase_ != Phase::Connecting) return;
  if (hal_.transport->relayed() && !relay_allowed()) {
    hal_.transport->close();
    drop_session("direct connection required for token or firmware verification");
    update_model();
    return;
  }
  if (!hal_.transport->relayed()) ++server_answers_;
  phase_ = Phase::Handshake;
  phase_since_ = now();
  last_rx_ = now();
  send_hello();
  update_model();
}

void App::on_transport_closed(std::string_view reason) {
  // Closes we initiated (timeouts, reconfiguration) were already handled.
  if (!transport_active_) return;
  drop_session(reason);
  update_model();
}

bool App::send(const json::Value& msg) {
  std::string text = msg.dump();
  if (hal_.transport->send_text(text)) return true;
  log(LogLevel::Warn, "send failed");
  return false;
}

void App::send_hello() {
  json::Value caps = json::Value::object();
  if (hal_.display) {
    DisplayInfo di = hal_.display->info();
    json::Value d = json::Value::object();
    d.set("width", di.width).set("height", di.height).set("color", true).set("charset", HG_CJK_FONT ? "cjk" : "latin1-cyrillic");
    if (di.round) d.set("shape", "round");
    if (ui_) {
      const UiLayout& l = ui_->layout();
      d.set("text_cols", l.body_cols).set("text_rows", l.body_rows);
      // A display that holds only a band of rows refuses images (h_image_start),
      // so it doesn't offer them: the host then shows its unsupported-image notice.
      if (hal_.display->framebuffer_rows() == 0) {
        json::Value img = json::Value::object();
        img.set("width", ui_->area().width).set("height", l.main_h).set("format", "rgb565");
        d.set("image", img);
      }
    }
    caps.set("display", d);
  }
  if (hal_.mic) {
    json::Value m = json::Value::object();
    m.set("rate", profile_.mic_rate).set("format", "pcm16");
    caps.set("mic", m);
  }
  if (hal_.speaker) {
    json::Value s = json::Value::object();
    s.set("rate", profile_.speaker_rate).set("format", "pcm16");
    if (hal_.speaker_decoder) {
      // "format" stays PCM16 for servers that predate "formats".
      json::Value formats = json::Value::array();
      formats.push("pcm16");
      formats.push(hal_.speaker_decoder->format());
      s.set("formats", formats);
    }
    if (const size_t bytes = hal_.speaker->buffer_bytes(); bytes && profile_.speaker_rate)
      s.set("buffer_ms", static_cast<int>(bytes * 1000 / (profile_.speaker_rate * 2ull)));
    caps.set("speaker", s);
  }
  json::Value inputs = json::Value::array();
  inputs.push("talk");
  if (profile_.touch_screen) inputs.push("touch");
  if (profile_.has_cancel_button) inputs.push("cancel");
  if (profile_.has_scroll_buttons) inputs.push("up").push("down");
  caps.set("inputs", inputs);
  caps.set("talk_mode", talk_mode_ == TalkMode::Tap ? "tap" : "hold");
  if (ui_ && can_open_dashboard()) {
    json::Value dash = json::Value::object();
    dash.set("v", can_page_widgets() ? kDashboardVersion : 1).set("rows", ui_->dash_rows());
    caps.set("dashboard", dash);
  }
  if (ui_) {
    // Structured cards (lists, progress, codes) and, where the board can pick a row, choices.
    json::Value card = json::Value::object();
    card.set("v", kCardVersion).set("items", static_cast<int>(kCardMaxItems));
    if (const int version = ui_->card_qr_version()) card.set("qr", static_cast<int>(kQrBytes[version - 1]));
    caps.set("card", card);
    if (can_choose()) {
      json::Value choice = json::Value::object();
      choice.set("v", kChoiceVersion).set("options", static_cast<int>(kChoiceMaxOptions));
      // A question wraps to this many lines of this many characters above the answers.
      choice.set("title_cols", ui_->layout().body_cols).set("title_lines", ui_->choice_question_lines());
      caps.set("choice", choice);
    }
  }
  caps.set("profiles", true);
  if (wifi_view && hal_.storage) caps.set("wifi", 1);
  if (ui_) caps.set("interpret", 1);  // it draws the mode; a device without a screen has nothing to draw
  if (ui_ && profile_.faces) {
    json::Value colour = json::Value::object().set("v", 2).set("px", colour_px_);
    if (colour_bands_) colour.set("frames", true);
    if (thumb_px_) colour.set("thumbs", thumb_px_);
    caps.set("faces", colour_px_ ? std::move(colour) : json::Value(1));
  }
  if (hal_.updater && !hal_.transport->relayed()) {
    json::Value ota = json::Value::object();
    ota.set("max_size", hal_.updater->capacity());
    caps.set("ota", ota);
  }

  json::Value acts = json::Value::array();
  for (const auto& a : actions_) {
    json::Value o = json::Value::object();
    o.set("name", a.name).set("description", a.description).set("params", a.params);
    acts.push(o);
  }
  json::Value sensors = json::Value::object();
  for (const auto& s : sensors_) sensors.set(s.first, s.second);

  json::Value hello = proto::message("hello");
  hello.set("proto", proto::kVersion)
      .set("device_id", device_id_)
      .set("name", name_)
      .set("board", profile_.board)
      .set("firmware", profile_.firmware)
      .set("caps", caps)
      .set("actions", acts)
      .set("sensors", sensors);
  const std::string stored = setting("profile", "");  // only what Hermes confirmed, never what it showed
  if (!stored.empty()) hello.set("profile", stored);
  if (face_) hello.set("face", face_->hash);
  json::Value held = json::Value::object();  // the thumbnails kept from an earlier connection
  for (const Thumb& t : thumb_slots_)
    if (t.ready) held.set(t.id, t.hash);
  if (thumb_px_) hello.set("thumbs", std::move(held));
  if (!access_token_.empty()) hello.set("token", access_token_);
  if (display_sleeping_) hello.set("display_sleeping", true);
  send(hello);
  sensors_dirty_ = false;
  display_sleep_sent_ = display_sleeping_;
}

void App::on_transport_text(std::string_view text) {
  last_rx_ = now();
  json::Value msg;
  std::string err;
  if (!json::parse(text, msg, &err) || !msg.is_object()) {
    log(LogLevel::Warn, "dropping malformed frame: " + err);
    traffic_at_ = now();  // not a ping, so it counts, like a binary frame that doesn't parse
    return;
  }
  const std::string& type = msg["type"].as_string();
  if (type != "ping") traffic_at_ = now();
  for (const auto& r : kRoutes) {
    if (type == r.type) {
      (this->*r.handler)(msg);
      update_model();
      return;
    }
  }
  log(LogLevel::Debug, "ignoring message type " + type);
}

void App::h_challenge(const json::Value& m) {
  if (phase_ != Phase::Handshake) return;
  const std::string& nonce = m["nonce"].as_string();
  json::Value auth = proto::message("auth");
  if (m["enrolled"].as_bool()) {
    auth.set("mac", proto::auth_mac(key_.data(), key_.size(), device_id_, nonce));
  } else {
    if (hal_.transport->relayed()) {
      hal_.transport->close();
      drop_session("enroll over Wi-Fi before using the phone relay");
      update_model();
      return;
    }
    // First contact: enroll the key. The server checks it hashes to device_id.
    auth.set("key", crypto::base64_encode(key_.data(), key_.size()));
  }
  send(auth);
}

void App::h_welcome(const json::Value& m) {
  if (phase_ != Phase::Handshake) return;
  phase_ = Phase::Online;
  phase_since_ = now();
  online_since_ = now();
  attempts_ = 0;
  paired_ = m["paired"].as_bool();
  unpaired_reason_.clear();  // the server says it again on this connection if it still holds
  // Hermes's language, for a device whose `language` is auto (docs/protocol.md#welcome-server--device).
  hermes_lang_ = hermes_language(m["language"].str_or(""));
  if (lang_auto_) lang_ = hermes_lang_.value_or(i18n::Lang::En);
  int hb = static_cast<int>(m["heartbeat_s"].as_int(20));
  heartbeat_ms_ = static_cast<uint32_t>(std::max(5, std::min(300, hb))) * 1000u;
  if (paired_) {
    pairing_code_.clear();
    pairing_command_.clear();
  }
  // The held face stays only if the welcome names it, paired (else revoked, or a new route: the mascot).
  if (face_ && (!paired_ || m["face"].as_string() != face_->hash)) face_.reset();
  log(LogLevel::Info, paired_ ? "online (paired)" : "online (waiting for pairing approval)");
  // Thumbnails go with pairing, like the face, and with the profiles no longer offered.
  thumb_in_.reset();
  set_agent_roster(m["profiles"]);
  if (m["profile"].is_string()) set_agent_profile(m["profile"].as_string());
  profile_pending_.clear();  // the welcome says which profile answers
  set_agent_name(m);
  // A freshly installed firmware has reached Hermes, so it can take the next update: keep it.
  if (hal_.updater && hal_.updater->pending_verify() && !hal_.transport->relayed()) {
    hal_.updater->confirm();
    if (!hal_.updater->pending_verify())
      log(LogLevel::Info, "new firmware " + profile_.firmware + " reached Hermes; keeping it");
  }
}

void App::set_agent_roster(const json::Value& profiles) {
  agent_profiles_.clear();
  for (const auto& p : profiles.elements()) {
    if (agent_profiles_.size() >= kMaxProfiles) break;
    const std::string& id = p["id"].as_string();
    if (id.empty()) continue;
    const std::string& name = p["name"].as_string();
    agent_profiles_.push_back({id, (name.empty() ? id : name).substr(0, 24)});
  }
  for (size_t i = 0; i < thumb_slots_.size(); ++i) {
    bool offered = false;
    for (const auto& p : agent_profiles_) offered = offered || p.id == thumb_slots_[i].id;
    if (!paired_ || !offered) drop_thumb(i);
  }
}

// The name the greeting uses in place of "Hermes": only from a paired welcome or `paired`, which say it
// again each time, so an unpaired device and a renamed or unnamed profile go back to "Hermes".
void App::set_agent_name(const json::Value& m) {
  std::string_view name = paired_ ? m["name"].str_or("") : std::string_view();
  size_t n = std::min<size_t>(name.size(), 24);
  // At most 24 bytes, cut before a character, not inside one.
  while (n < name.size() && n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) --n;
  agent_name_.assign(name.substr(0, n));
}

// Hermes's offered profiles changed while the device is connected (one created, deleted or taken off the
// offer): the new list replaces the welcome's. An open grid redraws in place, on the same page while it
// still has cells, else on the last one; with nothing left to switch to it closes. With keys the
// highlight stays on its profile, or on Settings, and the page is the one that holds it; a profile
// that left hands it to the cell that took its place. The profile answering the device is not changed
// here: Hermes sends `profile` for that.
void App::h_profiles(const json::Value& m) {
  if (phase_ != Phase::Online || !m["profiles"].is_array()) return;
  const bool keys = grid_keys() && profile_picker_open();
  const bool on_settings = keys && profile_sel_ >= static_cast<int>(agent_profiles_.size());
  const std::string held = keys && !on_settings ? agent_profiles_[static_cast<size_t>(profile_sel_)].id : std::string();
  set_agent_roster(m["profiles"]);
  if (profile_picker_open()) {
    if (agent_profiles_.size() < 2) {
      dismiss_overlay();
    } else {
      const int n = static_cast<int>(agent_profiles_.size());
      if (keys) {
        profile_sel_ = on_settings ? n : std::min(profile_sel_, n);
        for (int i = 0; i < n && !on_settings; ++i)
          if (agent_profiles_[static_cast<size_t>(i)].id == held) profile_sel_ = i;
      }
      update_model();
      const int per = ui_ ? ui_->profile_per_page(model_) : 0;
      const int cells = static_cast<int>(model_.dash.size());
      if (keys && per > 0) profile_page_ = profile_sel_ / per * per;
      else if (per > 0 && profile_page_ >= cells) profile_page_ = (cells - 1) / per * per;
    }
  }
  update_model();
}

void App::h_profile(const json::Value& m) {
  const std::string& error = m["error"].as_string();
  const std::string& profile = m["profile"].as_string();
  if (error.empty()) set_agent_profile(profile);  // a refusal changes nothing
  // Only the answer to a pending switch (its profile, or a refusal) ends the wait; a profile Hermes
  // sends on its own, such as a reset to default, does not.
  if (!profile_pending_.empty() && error.empty() && profile != profile_pending_) return;
  profile_pending_.clear();
  profile_notice(error.empty() ? tr(i18n::Msg::ProfileSwitched, {agent_profile_name()})
                 : tr(error == "busy"      ? i18n::Msg::ProfileRefusedBusy
                      : error == "unknown" ? i18n::Msg::ProfileRefusedUnknown
                                           : i18n::Msg::ProfileRefused));
}

void App::h_face(const json::Value& m) {
  // A face or a clear for another profile is late: it must not touch this profile's face.
  if (!profile_.faces || !paired_ || m["profile"].as_string() != agent_profile_) return;
  drop_face();
  const std::string& bits = m["bits"].as_string();
  if (bits.empty()) return;
  const std::string& hash = m["hash"].as_string();
  mascot::Face face;
  if (hash.empty() || hash.size() > 64 || !mascot::parse(bits, face)) {
    log(LogLevel::Warn, "ignored a malformed face");
    return;
  }
  face.hash = hash;
  face_ = std::move(face);
}

size_t App::thumb_slot(const std::string& id) const {
  for (size_t i = 0; i < thumb_slots_.size(); ++i)
    if (!thumb_slots_[i].id.empty() && thumb_slots_[i].id == id) return i;
  return kMaxProfiles;
}

void App::drop_thumb(size_t slot) {
  if (slot >= thumb_slots_.size() || thumb_slots_[slot].id.empty()) return;
  if (thumb_in_ && thumb_in_->slot == slot) thumb_in_.reset();
  thumb_slots_[slot] = Thumb{};
  ++thumbs_rev_;
}

void App::drop_thumbs() {
  for (size_t i = 0; i < thumb_slots_.size(); ++i) drop_thumb(i);
  thumb_in_.reset();
}

// A profile's thumbnail goes back to its initial.
void App::h_face_thumb(const json::Value& m) {
  if (!thumb_px_ || !paired_) return;
  drop_thumb(thumb_slot(m["profile"].as_string()));
  update_model();
}

// A profile's thumbnail: checked whole, then its pixels on channel 4 go into its slot (face_chunk), and
// face.thumb.end shows it. The slot shows the initial meanwhile; other profiles' thumbnails stay.
void App::h_face_thumb_start(const json::Value& m) {
  if (!thumb_px_ || !paired_) return;
  thumb_in_.reset();
  const std::string& id = m["profile"].as_string();
  const std::string& hash = m["hash"].as_string();
  const int64_t stream = whole_in(m["stream"], 0, 255);
  bool offered = false;
  for (const auto& p : agent_profiles_) offered = offered || p.id == id;
  if (!offered || hash.empty() || hash.size() > 64 || stream < 0 || whole_in(m["width"], thumb_px_, thumb_px_) < 0 ||
      whole_in(m["height"], thumb_px_, thumb_px_) < 0 || m["format"].as_string() != "rgb565") {
    log(LogLevel::Warn, "ignored a malformed profile thumbnail");
    return;
  }
  size_t slot = thumb_slot(id);
  if (slot == kMaxProfiles) {  // a free slot, else one whose profile is no longer offered
    for (size_t i = 0; i < thumb_slots_.size() && slot == kMaxProfiles; ++i)
      if (thumb_slots_[i].id.empty()) slot = i;
    for (size_t i = 0; i < thumb_slots_.size() && slot == kMaxProfiles; ++i) {
      bool kept = false;
      for (const auto& p : agent_profiles_) kept = kept || p.id == thumb_slots_[i].id;
      if (!kept) slot = i;
    }
    if (slot == kMaxProfiles) return;  // cannot happen: the roster holds at most kMaxProfiles
  }
  drop_thumb(slot);
  thumb_slots_[slot].id = id;
  thumb_slots_[slot].hash = hash;
  thumb_in_ = ThumbTransfer{static_cast<int>(stream), slot};
  update_model();
}

void App::h_face_thumb_end(const json::Value& m) {
  if (!thumb_in_ || whole_in(m["stream"], 0, 255) != thumb_in_->stream) return;
  const size_t slot = thumb_in_->slot;
  if (thumb_in_->got == static_cast<size_t>(thumb_px_) * thumb_px_ * 2) {
    thumb_slots_[slot].ready = true;
    ++thumbs_rev_;
  } else {
    log(LogLevel::Warn, "dropped a profile thumbnail that ended short");
    thumb_slots_[slot] = Thumb{};
  }
  thumb_in_.reset();
  update_model();
}

void App::drop_face() {
  face_.reset();
  face_in_.reset();
}

// A colour face: checked whole before a byte of it is kept, then its pixels on channel 4 (face_chunk)
// go straight into colour_, and face.end shows it. The mascot shows meanwhile.
void App::h_face_start(const json::Value& m) {
  if (!colour_px_ || !paired_ || m["profile"].as_string() != agent_profile_) return;
  drop_face();
  const std::string& hash = m["hash"].as_string();
  const auto& a = m["anchors"].elements();
  int64_t v[10] = {};
  bool ok = a.size() == 10;
  for (size_t i = 0; ok && i < 10; ++i) ok = (v[i] = whole_in(a[i], 0, 1000)) >= 0;
  mascot::Anchors anchors;
  const int64_t stream = whole_in(m["stream"], 0, 255);
  mascot::Band blink, talk;
  ok = ok && band_in(m["blink"], colour_px_, blink) && band_in(m["talk"], colour_px_, talk) &&
       blink.rows + talk.rows <= colour_bands_;
  if (!ok || !mascot::make_anchors(v, anchors) || hash.empty() || hash.size() > 64 || stream < 0 ||
      whole_in(m["width"], colour_px_, colour_px_) < 0 || whole_in(m["height"], colour_px_, colour_px_) < 0 ||
      m["format"].as_string() != "rgb565") {
    log(LogLevel::Warn, "ignored a malformed colour face");
    return;
  }
  face_in_ = FaceTransfer{static_cast<int>(stream), hash, anchors, blink, talk};
}

// The bytes of the colour face face_in_ brings: the picture, then its bands.
size_t App::face_bytes() const {
  return static_cast<size_t>(colour_px_) * (colour_px_ + face_in_->blink.rows + face_in_->talk.rows) * 2;
}

void App::face_chunk(uint8_t stream, uint16_t seq, const uint8_t* data, size_t len) {
  if (thumb_in_ && stream == thumb_in_->stream) {  // a profile thumbnail's pixels, on the same channel
    const size_t total = static_cast<size_t>(thumb_px_) * thumb_px_ * 2;
    if (seq != thumb_in_->seq || len > total - thumb_in_->got) {
      log(LogLevel::Warn, "dropped a profile thumbnail: a chunk out of place");
      thumb_slots_[thumb_in_->slot] = Thumb{};
      thumb_in_.reset();
      return;
    }
    std::memcpy(reinterpret_cast<uint8_t*>(thumbs_.get()) + thumb_in_->slot * total + thumb_in_->got, data, len);
    thumb_in_->got += len;
    ++thumb_in_->seq;
    return;
  }
  if (!face_in_ || stream != face_in_->stream) return;
  const size_t total = face_bytes();
  if (seq != face_in_->seq || len > total - face_in_->got) {
    log(LogLevel::Warn, "dropped a colour face: a chunk out of place");
    face_in_.reset();
    return;
  }
  // The wire is little-endian RGB565, as the framebuffer's native order is on every target.
  std::memcpy(reinterpret_cast<uint8_t*>(colour_.get()) + face_in_->got, data, len);
  face_in_->got += len;
  ++face_in_->seq;
}

void App::h_face_end(const json::Value& m) {
  if (!face_in_ || whole_in(m["stream"], 0, 255) != face_in_->stream) return;
  if (face_in_->got == face_bytes()) {
    mascot::Face face;
    face.hash = face_in_->hash;
    face.rgb565 = colour_.get();
    face.px = static_cast<uint16_t>(colour_px_);
    face.blink = face_in_->blink;
    face.blink.rgb565 = face.rgb565 + colour_px_ * colour_px_;
    face.talk = face_in_->talk;
    face.talk.rgb565 = face.blink.rgb565 + colour_px_ * face.blink.rows;
    face.anchors = face_in_->anchors;
    face_ = std::move(face);
  } else {
    log(LogLevel::Warn, "dropped a colour face that ended short");
  }
  face_in_.reset();
}

// The notice line and the open settings item; not the hint bar, which settings hides.
void App::profile_notice(std::string text) {
  if (menu_ == Menu::Profile) check_result_ = text;
  notice_ = std::move(text);
  notice_until_ = now() + 4000;
}

void App::set_agent_profile(const std::string& id) {
  if (id.empty()) return;
  if (id != agent_profile_) drop_face();  // the mascot until the new profile's face arrives
  agent_profile_ = id;
  if (!hal_.storage || setting("profile", "default") == id) return;
  if (id == "default") hal_.storage->erase("profile");
  else if (!hal_.storage->set("profile", id)) log(LogLevel::Warn, "could not save profile");
}

std::string App::agent_profile_name() const {
  for (const auto& p : agent_profiles_)
    if (p.id == agent_profile_) return p.name;
  return agent_profile_;
}

bool App::can_switch_profile() const {
  return phase_ == Phase::Online && paired_ && agent_profiles_.size() > 1 && mode_ == Mode::Idle && !prompt_showing() &&
         !ota_busy() && !wifi_setup_open() && profile_pending_.empty();
}

bool App::next_agent_profile() {
  size_t i = 0;
  while (i < agent_profiles_.size() && agent_profiles_[i].id != agent_profile_) ++i;
  return select_agent_profile(i < agent_profiles_.size() ? (i + 1) % agent_profiles_.size() : 0);
}

bool App::select_agent_profile(size_t index) {
  if (!can_switch_profile() || index >= agent_profiles_.size()) return false;
  if (profile_picker_open()) dismiss_overlay();
  const AgentProfile& next = agent_profiles_[index];
  if (next.id != agent_profile_) {
    json::Value msg = proto::message("profile.select");
    msg.set("profile", next.id);
    if (send(msg)) {
      profile_pending_ = next.id;
      profile_pending_at_ = now();
      profile_notice(tr(i18n::Msg::ProfileSwitching, {next.name}));
      notice_until_ = now() + kProfileReplyMs;  // shown until the answer replaces it
    } else {
      profile_notice(tr(i18n::Msg::ProfileCantSwitch));
    }
  }
  update_model();
  return true;
}

bool App::profile_name_hit(int x, int y) const { return ui_ && !display_sleeping_ && ui_->name_hit(model_, x, y); }

bool App::open_profile_picker() {
  if (!has_profile_grid() || !can_switch_profile()) return false;
  if (settings_open()) close_settings();
  overlay_ = Overlay::Profiles;
  overlay_until_ = 0;
  profile_page_ = 0;
  notice_.clear();
  // Open at the page that holds the current profile, highlighted for keys (TALK there closes the grid
  // without a switch); the page size is the grid that fits this panel.
  size_t i = 0;
  while (i < agent_profiles_.size() && agent_profiles_[i].id != agent_profile_) ++i;
  profile_sel_ = i < agent_profiles_.size() ? static_cast<int>(i) : 0;
  update_model();
  const int per = ui_ ? ui_->profile_per_page(model_) : 0;
  if (per > 0 && i < agent_profiles_.size() && static_cast<int>(i) >= per) {
    profile_page_ = static_cast<int>(i) / per * per;
    update_model();
  }
  return true;
}

bool App::profile_swipe_opens() const {
  return profile_.touch_screen && !display_sleeping_ && model_.screen == Screen::Ready && !settings_open() &&
         can_switch_profile();
}

int App::profile_per_page() const { return ui_ && profile_picker_open() ? ui_->profile_per_page(model_) : 0; }

bool App::profile_page_step(int dir) {
  if (!profile_picker_open() || !ui_) return false;
  const int n = static_cast<int>(agent_profiles_.size()) + 1, per = ui_->profile_per_page(model_);  // + Settings
  if (per <= 0 || n <= per) return false;
  const int pages = (n + per - 1) / per;
  const int page = (profile_page_ / per + (dir < 0 ? pages - 1 : 1)) % pages;
  profile_page_ = page * per;
  update_model();
  return true;
}

bool App::widgets_can_open() const {
  return can_page_widgets() && !widgets_.empty() && paired_ && !display_sleeping_ && !settings_open() &&
         model_.screen == Screen::Ready && model_.hero;  // not over a reply still being read
}

bool App::open_widgets() {
  if (!widgets_can_open()) return false;
  overlay_ = Overlay::Widgets;
  overlay_until_ = 0;
  widget_index_ = 0;
  update_model();
  return true;
}

bool App::widget_step(int dir) {
  if (!widgets_open()) return false;
  widget_index_ += dir < 0 ? -1 : 1;
  if (widget_index_ < 0 || widget_index_ >= static_cast<int>(widgets_.size())) dismiss_overlay();
  update_model();
  return true;
}

bool App::show_reply_text() {
  if (model_.screen != Screen::Responding || !model_.hero || reply_.empty()) return false;
  reply_shown_ = true;
  update_model();
  return true;
}

int App::profile_row_hit(int x, int y) const { return ui_ ? ui_->profile_row_hit(model_, x, y) : -1; }

void App::profile_tap(int x, int y) { profile_choose(profile_row_hit(x, y)); }

void App::profile_choose(int cell) {
  if (cell >= 0 && cell == model_.settings_row) {
    open_settings();  // the gear: the grid closes under Settings
  } else if (cell >= 0 && static_cast<size_t>(cell) < agent_profiles_.size() &&
             agent_profiles_[static_cast<size_t>(cell)].id == agent_profile_) {
    // The current profile asks Hermes for nothing, so it closes the grid also when a switch is not
    // possible now (a turn began under the open grid).
    if (profile_picker_open()) dismiss_overlay();
    update_model();
  } else if (cell >= 0) {
    select_agent_profile(static_cast<size_t>(cell));
  }
}

// As the settings list does, the highlight goes round from the last cell to the first, and back.
void App::profile_move(int dir) {
  const int cells = static_cast<int>(agent_profiles_.size()) + 1;  // + Settings
  profile_sel_ = ((profile_sel_ + (dir < 0 ? -1 : 1)) % cells + cells) % cells;
  const int per = ui_ ? ui_->profile_per_page(model_) : 0;
  if (per > 0) profile_page_ = profile_sel_ / per * per;  // the page that holds it
}

void App::h_pairing(const json::Value& m) {
  paired_ = false;
  pairing_code_ = m["code"].as_string();
  pairing_command_ = m["command"].as_string();
  unpaired_reason_.clear();
}

void App::h_paired(const json::Value& m) {
  paired_ = true;
  set_agent_name(m);
  pairing_code_.clear();
  pairing_command_.clear();
  unpaired_reason_.clear();
  set_hint_flash(tr(i18n::Msg::PairedWithHermes));
}

void App::h_unpaired(const json::Value& m) {
  paired_ = false;
  interpret_off();
  unpaired_reason_ = m["reason"].as_string();
  agent_name_.clear();
  if (unpaired_reason_ == "routed") {  // no code can let it in: drop one shown before
    pairing_code_.clear();
    pairing_command_.clear();
  }
  drop_face();
  discard_recording();
  drop_thumbs();
  mode_ = Mode::Idle;
  stop_playback();
}

// --------------------------------------------------------------------------
// Conversation

bool App::awaiting_hermes() const {
  return (phase_ == Phase::Connecting || phase_ == Phase::Handshake) && fatal_.empty() && hal_.transport &&
         !hal_.transport->relayed() && can_change_network();
}

bool App::can_change_network(bool asked) const {
  const bool reading = !reply_.empty() && static_cast<int32_t>(reply_until_ - now()) > 0;
  return !screen_busy() && !link_busy() && (asked || !settings_open()) && !alarm_ && !reading;
}

void App::set_wifi_wait(const std::string& ssid, int seconds) {
  if (seconds == wifi_wait_s_ && ssid == wifi_wait_ssid_) return;
  wifi_wait_ssid_ = ssid;
  wifi_wait_s_ = seconds;
  if (phase_ == Phase::Connecting) update_model();
}

bool App::can_talk() const { return phase_ == Phase::Online && paired_ && ota_ != Ota::Receiving; }

void App::turn_takes_screen() {
  if (overlay_ == Overlay::Widgets) dismiss_overlay();
}

void App::h_turn_start(const json::Value& m) {
  wake_display();
  turn_takes_screen();
  active_turn_ = m["turn"].as_string();
  turn_done_ = false;
  turn_started_ = true;
  reply_final_ = false;
  last_turn_rx_ = now();
  if (!recording_unsent()) {
    if (mode_ != Mode::Thinking) {
      reply_.clear();
      scroll_ = -1;
    }
    mode_ = Mode::Thinking;
    mode_since_ = now();
  }
  status_.clear();
}

void App::h_turn_end(const json::Value& m) {
  const std::string& turn = m["turn"].as_string();
  if (!active_turn_.empty() && !turn.empty() && turn != active_turn_) return;
  turn_done_ = true;
  last_turn_rx_ = now();
  if (m["outcome"].as_string() == "failure" && reply_.empty()) {
    notice_ = tr(i18n::Msg::RequestFailed);
    notice_until_ = now() + 8000;
  }
  // A recording still uploading is the next turn: the one that ended is an earlier one.
  if (mode_ == Mode::Thinking && !rec_on_) {
    mode_ = reply_.empty() ? Mode::Idle : Mode::Responding;
    mode_since_ = now();
  }
}

void App::h_interpret(const json::Value& m) {
  if (!m["on"].as_bool()) {
    interpret_off();
    return;
  }
  wake_display();
  // From here on the gadget may be in other hands: a question or a choice on screen goes
  // unanswered, as when it expires, and none is shown while the mode lasts (h_prompt, h_choice).
  clear_prompt();
  clear_choice();
  if (!interpret_) {
    // The mode starts (a new label for a mode already on comes here too, and keeps the translation):
    // the owner's last exchange is not left under the label, where UP could also bring it back, and
    // a card, an image or a list of the owner's that is up goes.
    reply_.clear();
    user_echo_.clear();
    scroll_ = -1;
    reply_until_ = now();
    dismiss_overlay();
    // And what was said to the owner in passing: a notice ("Approved") and the phrase of a turn
    // still working for them.
    notice_.clear();
    notice_until_ = 0;
    status_.clear();
  }
  interpret_ = true;
  interpret_label_ = m["label"].as_string().substr(0, 24);
}

void App::interpret_off() {
  interpret_ = false;
  interpret_label_.clear();
}

void App::interpret_text(UiModel& m) {
  if (m.detail.empty()) m.detail = user_echo_;
  if (!ui_ || m.body.empty()) return;
  // Large where the whole translation fits the screen that way; a longer one keeps the base size.
  m.body_scale = 1;
  if (static_cast<int>(wrap_text(m.body, ui_->body_cols(m)).size()) > ui_->body_rows(m)) m.body_scale = 0;
}

void App::h_status(const json::Value& m) {
  status_ = m["text"].as_string();
  last_turn_rx_ = now();
}

void App::h_transcript(const json::Value& m) {
  // What speech-to-text heard; shown as the user's line while Hermes works.
  user_echo_ = m["text"].as_string();
  last_turn_rx_ = now();
  if (status_ == "Sending...") status_.clear();
}

void App::h_reply_delta(const json::Value& m) {
  wake_display();
  if (face_down_) reply_while_face_down_ = true;  // shown from the top on the turn-over
  if (recording_unsent()) return;
  turn_takes_screen();
  reply_ = m["text"].as_string();
  reply_unread_ = true;
  scroll_ = -1;
  last_turn_rx_ = now();
  if (mode_ != Mode::Responding) {
    mode_ = Mode::Responding;
    mode_since_ = now();
  }
}

void App::h_reply(const json::Value& m) {
  wake_display();
  if (face_down_ && !m["interim"].as_bool()) reply_while_face_down_ = true;
  last_turn_rx_ = now();
  const std::string& text = m["text"].as_string();
  if (m["interim"].as_bool()) {
    status_ = text;
    return;
  }
  if (recording_unsent()) return;
  turn_takes_screen();
  reply_ = text;
  reply_final_ = true;
  reply_unread_ = true;
  scroll_ = 0;  // a finished reply is read from the top
  page_at_ = now() + page_dwell_ms();
  status_.clear();
  mode_ = Mode::Responding;
  mode_since_ = now();
}

void App::h_audio_start(const json::Value& m) {
  if (face_down_) return;  // face down mutes Hermes; the stream is never begun, its frames are dropped
  alarm_ringing_ = false;  // Hermes speaks now: the alarm stays on screen, quiet
  close_setup_screens();
  wake_display();
  if (settings_open()) close_settings();
  if (!hal_.speaker || recording_unsent()) return;
  uint32_t rate = static_cast<uint32_t>(m["rate"].as_int(profile_.speaker_rate));
  const std::string_view format = m["format"].str_or("pcm16");
  const bool decoded = hal_.speaker_decoder && format == hal_.speaker_decoder->format();
  if (format != "pcm16" && !decoded) {
    log(LogLevel::Warn, "unsupported audio format");
    return;
  }
  if (decoded && !hal_.speaker_decoder->begin(rate)) {
    log(LogLevel::Warn, "decoder refused stream");
    return;
  }
  if (!hal_.speaker->begin(rate)) {
    log(LogLevel::Warn, "speaker refused stream");
    return;
  }
  in_stream_ = static_cast<int>(m["stream"].as_int(0));
  in_decoded_ = decoded;
  in_rate_ = rate;
  last_turn_rx_ = now();
  status_.clear();  // audible reply: the working-state phrase is over
  turn_takes_screen();
  if (mode_ != Mode::Responding) {
    mode_ = Mode::Responding;
    mode_since_ = now();
  }
}

void App::h_audio_end(const json::Value& m) {
  if (in_stream_ < 0 || m["stream"].as_int(-1) != in_stream_) return;
  hal_.speaker->end();
  in_stream_ = -1;
}

void App::h_audio_abort(const json::Value& m) {
  if (in_stream_ < 0 || m["stream"].as_int(-1) != in_stream_) return;
  stop_playback();
}

void App::stop_playback() {
  if (hal_.speaker && (in_stream_ >= 0 || hal_.speaker->busy())) hal_.speaker->abort();
  in_stream_ = -1;
}

bool App::speaking() const { return hal_.speaker && (in_stream_ >= 0 || hal_.speaker->busy()); }

void App::on_transport_binary(const uint8_t* data, size_t len) {
  last_rx_ = now();
  traffic_at_ = now();
  proto::BinaryFrame f;
  if (!proto::parse_binary(data, len, f)) return;
  if (f.channel == proto::Channel::Face) {
    face_chunk(f.stream, f.seq, f.payload, f.payload_len);
    return;
  }
  if (f.channel == proto::Channel::Firmware) {
    const Ota before = ota_;
    ota_chunk(f.stream, f.seq, f.payload, f.payload_len);
    if (ota_ != before) update_model();  // a failed chunk ends the update screen
    return;
  }
  if (f.channel == proto::Channel::Audio) {
    if (in_stream_ < 0 || f.stream != in_stream_ || !hal_.speaker) return;
    if (in_decoded_) {
      constexpr size_t kMaxPacketMs = 120;  // the longest Opus packet
      pcm_buf_.resize(static_cast<size_t>(in_rate_) * kMaxPacketMs / 1000);  // the stream's rate, not the profile's
      const int n = hal_.speaker_decoder->decode(f.payload, f.payload_len, pcm_buf_.data(), pcm_buf_.size());
      if (n > 0) hal_.speaker->write(pcm_buf_.data(), static_cast<size_t>(n));
      return;
    }
    size_t n = f.payload_len / 2;
    pcm_buf_.resize(n);
    std::memcpy(pcm_buf_.data(), f.payload, n * 2);  // payload may be unaligned
    hal_.speaker->write(pcm_buf_.data(), n);
    return;
  }
  if (f.channel == proto::Channel::Image) {
    if (image_stream_ < 0 || f.stream != image_stream_ || !hal_.display) return;
    Canvas c = ui_->canvas();
    const UiLayout& l = ui_->layout();
    c.set_clip_rows(l.main_y, l.main_y + l.main_h);
    size_t total = static_cast<size_t>(image_w_) * static_cast<size_t>(image_h_);
    size_t n = std::min(f.payload_len / 2, total - std::min(total, image_px_));
    pcm_buf_.resize(n);  // reuse as a u16 scratch buffer
    std::memcpy(pcm_buf_.data(), f.payload, n * 2);
    const uint16_t* px = reinterpret_cast<const uint16_t*>(pcm_buf_.data());
    int first_row = static_cast<int>(image_px_ / static_cast<size_t>(image_w_));
    size_t i = 0;
    while (i < n) {
      int row = static_cast<int>((image_px_ + i) / static_cast<size_t>(image_w_));
      int col = static_cast<int>((image_px_ + i) % static_cast<size_t>(image_w_));
      int run = std::min<int>(image_w_ - col, static_cast<int>(n - i));
      c.blit(image_x_ + col, image_y_ + row, run, 1, px + i);
      i += static_cast<size_t>(run);
    }
    image_px_ += n;
    int last_row = static_cast<int>((image_px_ + static_cast<size_t>(image_w_) - 1) / static_cast<size_t>(image_w_));
    int y0 = std::max(l.main_y, image_y_ + first_row);
    int y1 = std::min(l.main_y + l.main_h, image_y_ + last_row);
    if (y1 > y0) ui_->flush(y0, y1);
  }
}

void App::h_display(const json::Value& m) {
  if (alarm_) dismiss_alarm();  // a card replaces the alarm
  wake_display();
  // A card with the id of the one on screen updates it in place: the reader keeps their place.
  const std::string& id = m["id"].as_string();
  const bool update = !id.empty() && overlay_ == Overlay::Card && id == card_id_;
  card_id_ = id;
  card_title_ = m["title"].as_string();
  card_body_ = m["body"].as_string();
  card_items_.clear();
  const json::Value& items = m["items"];
  for (size_t i = 0; i < items.size() && card_items_.size() < kCardMaxItems; ++i)
    if (items[i].is_string()) card_items_.push_back(items[i].as_string());
  card_progress_ = m["progress"].is_number()
                       ? static_cast<int8_t>(std::clamp<int64_t>(m["progress"].as_int(), 0, 100))
                       : int8_t(-1);
  card_qr_ = {};
  if (const std::string& text = m["qr"].as_string(); !text.empty()) {
    card_qr_ = qr::encode(text);
    // A code this screen cannot draw large enough to scan shows as its text instead.
    if (!card_qr_.ok() || !ui_ || !ui_->card_qr_scale(card_qr_.size)) {
      card_qr_ = {};
      card_body_ += (card_body_.empty() ? "" : "\n") + text;
    }
  }
  if (!update) {
    card_scroll_ = 0;
    page_at_ = now() + page_dwell_ms();
  }
  double ttl = m["ttl_s"].as_number(kDefaultCardMs / 1000.0);
  overlay_ = Overlay::Card;
  overlay_until_ = ttl <= 0 ? 0 : now() + static_cast<uint32_t>(ttl * 1000);
}

// A full snapshot: it replaces what the dashboard showed. Unlike a card it doesn't
// light the screen; the user opens the dashboard to look.
void App::h_dashboard(const json::Value& m) {
  const int64_t v = m["v"].as_int(1);
  if (v < 1 || v > (can_page_widgets() ? kDashboardVersion : 1)) return;  // a layout this firmware can't draw
  auto tone = [](std::string_view state) {
    if (state == "busy") return DashRow::Tone::Busy;
    if (state == "waiting") return DashRow::Tone::Waiting;
    if (state == "ok") return DashRow::Tone::Good;
    if (state == "warn") return DashRow::Tone::Warn;
    if (state == "bad") return DashRow::Tone::Bad;
    return DashRow::Tone::Dim;
  };
  std::vector<DashRow> rows;
  int busy = 0, waiting = 0;
  const json::Value& sessions = m["sessions"];
  rows.push_back({tr(i18n::Msg::HermesSessions), "", DashRow::Tone::Dim, true});
  for (size_t i = 0; i < sessions.size() && i < kDashMaxEach; ++i) {
    const json::Value& s = sessions[i];
    const std::string state(s["state"].str_or("idle"));
    busy += state == "busy";
    waiting += state == "waiting";
    const std::string shown = state == "waiting" ? tr(i18n::Msg::DashApproval)
                              : state == "busy"  ? tr(i18n::Msg::DashBusy)
                              : state == "idle"  ? tr(i18n::Msg::DashIdle)
                                                 : state;
    rows.push_back({s["label"].as_string(), shown, tone(state), false});
  }
  if (rows.size() == 1) rows.push_back({tr(i18n::Msg::NoSessions), "", DashRow::Tone::Dim, false});
  const json::Value& tiles = m["tiles"];
  if (tiles.size()) rows.push_back({tr(i18n::Msg::DashStatus), "", DashRow::Tone::Dim, true});
  for (size_t i = 0; i < tiles.size() && i < kDashMaxEach; ++i) {
    const json::Value& t = tiles[i];
    rows.push_back({t["label"].as_string(), t["value"].as_string(), tone(t["state"].str_or("")), false});
  }
  dash_rows_ = std::move(rows);
  dash_headline_ = waiting ? tr(i18n::Msg::NWaiting, {std::to_string(waiting)})
                   : busy  ? tr(i18n::Msg::NBusy, {std::to_string(busy)})
                           : std::string(tr(i18n::Msg::AllIdle));
  dashboard_ready_ = true;
  // Widgets (layout 2): a snapshot too, so a message without them clears them.
  std::vector<Widget> widgets;
  const json::Value& list = m["widgets"];
  for (size_t i = 0; v >= 2 && i < list.size() && widgets.size() < kWidgetMax; ++i) {
    const json::Value& w = list[i];
    const std::string kind(w["kind"].str_or(""));
    // Text the host already cut to this device's line; a longer one is cut here, between characters.
    auto text = [&w](const char* key) {
      const std::string& s = w[key].as_string();
      return s.substr(0, font::prefix(s, kWidgetText));
    };
    Widget out;
    out.label = text("label");
    out.tone = tone(w["state"].str_or(""));
    // A widget with nothing to draw (a missing value, items that are no list) is no page.
    if (kind == "value") {
      out.kind = Widget::Kind::Value;
      out.value = text("value");
      out.unit = text("unit");
      if (out.value.empty()) continue;
    } else if (kind == "progress") {
      out.kind = Widget::Kind::Progress;
      if (!w["percent"].is_number()) continue;
      out.percent = static_cast<uint8_t>(std::clamp<double>(w["percent"].as_number(0), 0, 100));
    } else if (kind == "list") {
      out.kind = Widget::Kind::List;
      const json::Value& items = w["items"];
      for (size_t k = 0; items.is_array() && k < items.size() && out.items.size() < kWidgetItems; ++k) {
        const std::string& item = items[k].as_string();
        if (!item.empty()) out.items.push_back(item.substr(0, font::prefix(item, kWidgetText)));
      }
      if (out.items.empty()) continue;
    } else if (kind == "headline") {
      out.kind = Widget::Kind::Headline;
      out.value = text("title");
      out.text = text("text");
      if (out.value.empty()) continue;
    } else {
      continue;  // a kind a later firmware draws
    }
    widgets.push_back(std::move(out));
  }
  widgets_ = std::move(widgets);
  if (widgets_.empty()) {
    if (overlay_ == Overlay::Widgets) dismiss_overlay();
  } else {
    widget_index_ = std::min(widget_index_, static_cast<int>(widgets_.size()) - 1);
  }
  if (ui_) dash_scroll_ = std::min(dash_scroll_, std::max(0, static_cast<int>(dash_rows_.size()) - ui_->dash_rows()));
}

void App::h_image_start(const json::Value& m) {
  if (alarm_) dismiss_alarm();  // an image draws straight into the screen as it arrives
  close_setup_screens();
  wake_display();
  if (settings_open()) close_settings();
  if (!hal_.display || !ui_) return;
  const UiLayout& l = ui_->layout();
  const DisplayInfo& di = ui_->area();
  image_w_ = static_cast<int>(m["width"].as_int(0));
  image_h_ = static_cast<int>(m["height"].as_int(0));
  // An image is composed in the framebuffer over several packets, so a panel
  // that only holds a band of rows (no PSRAM) has nowhere to keep it.
  if (hal_.display->framebuffer_rows() > 0) {
    log(LogLevel::Warn, "rejecting image: this display has no full framebuffer");
    image_stream_ = -1;
    return;
  }
  if (image_w_ <= 0 || image_h_ <= 0 || image_w_ > di.width || image_h_ > l.main_h ||
      m["format"].str_or("rgb565") != "rgb565") {
    log(LogLevel::Warn, "rejecting image with unsupported geometry");
    image_stream_ = -1;
    return;
  }
  image_stream_ = static_cast<int>(m["stream"].as_int(0));
  image_px_ = 0;
  image_x_ = (di.width - image_w_) / 2;
  image_y_ = l.main_y + (l.main_h - image_h_) / 2;
  // Clear the image area once; rows then stream in.
  Canvas c = ui_->canvas();
  c.set_clip_rows(l.main_y, l.main_y + l.main_h);
  c.fill_rect(0, l.main_y, di.width, l.main_h, rgb565(0, 0, 0));
  ui_->flush(l.main_y, l.main_y + l.main_h);
  overlay_ = Overlay::Image;
  double ttl = m["ttl_s"].as_number(30);
  overlay_until_ = ttl <= 0 ? 0 : now() + static_cast<uint32_t>(ttl * 1000);
}

void App::h_image_end(const json::Value& m) {
  if (m["stream"].as_int(-1) == image_stream_) image_stream_ = -1;
}

void App::h_prompt(const json::Value& m) {
  if (interpret_) return;  // whoever holds an interpreting gadget answers nothing for its owner
  close_setup_screens();
  wake_display();
  if (settings_open()) close_settings();
  const std::string& id = m["id"].as_string();
  if (id.empty()) return;
  if (profile_picker_open()) dismiss_overlay();  // its taps would go to the grid, not the answer
  prompt_id_ = id;
  prompt_title_ = m["title"].as_string();
  prompt_text_ = m["text"].as_string();
  prompt_since_ = now();
  double ttl = m["ttl_s"].as_number(0);
  prompt_until_ = ttl <= 0 ? 0 : now() + static_cast<uint32_t>(ttl * 1000);
  // The question goes first: a showing alarm steps back and rings again once the question is gone.
  if (alarm_) {
    dismiss_alarm();
    timer_due_ = true;
  }
}

void App::h_prompt_close(const json::Value& m) {
  const std::string& id = m["id"].as_string();
  if (id.empty() || id == prompt_id_) clear_prompt();
}

bool App::prompt_showing() const {
  return (!prompt_id_.empty() || !choice_id_.empty()) && mode_ != Mode::Listening;
}

bool App::touch_presses_talk() const {
  // Everywhere else TALK records, sends a tap-mode recording or flashes why it can't.
  return touch_talk_ || settings_open() || prompt_showing() || (alarm_ && model_.screen == Screen::Alarm);
}

bool App::prompt_armed(uint32_t pressed_at) const {
  // Guards against a press meant for something else landing on a question that just appeared.
  return static_cast<int32_t>(pressed_at - prompt_since_) >= static_cast<int32_t>(kPromptArmMs);
}

bool App::question_takes_press(uint32_t held_ms) const {
  if (!prompt_showing()) return true;
  const uint32_t pressed_at = now() - held_ms;
  return choice_showing() ? choice_armed(pressed_at) : prompt_armed(pressed_at);
}

void App::answer_prompt(bool yes) {
  if (prompt_id_.empty()) return;
  json::Value reply = proto::message("prompt.reply");
  reply.set("id", prompt_id_).set("answer", yes ? "yes" : "no");
  send(reply);
  clear_prompt();
  last_turn_rx_ = now();  // Hermes resumes the turn from here
  set_hint_flash(tr(yes ? i18n::Msg::AnsweredYes : i18n::Msg::AnsweredNo));
}

void App::clear_prompt() {
  prompt_id_.clear();
  prompt_title_.clear();
  prompt_text_.clear();
  prompt_until_ = 0;
}

// A choice: a title and a few answers, one of which the user picks (docs/protocol.md#questions).
void App::h_choice(const json::Value& m) {
  const std::string& id = m["id"].as_string();
  std::vector<std::string> options;
  const json::Value& given = m["options"];
  // An index answers the list as it was sent: a list with an entry that is not text is refused
  // whole, since leaving the entry out would shift every index after it.
  for (size_t i = 0; i < given.size(); ++i) {
    if (!given[i].is_string()) return;
    if (options.size() < kChoiceMaxOptions) options.push_back(given[i].as_string());
  }
  if (id.empty() || options.size() < 2 || !can_choose() || interpret_) return;
  close_setup_screens();
  wake_display();
  if (settings_open()) close_settings();
  if (profile_picker_open()) dismiss_overlay();  // its taps would go to the grid, not the answers
  choice_id_ = id;
  choice_title_ = m["title"].as_string();
  choice_options_ = std::move(options);
  choice_sel_ = choice_first_ = 0;
  choice_drag_first_ = -1;  // a drag of the choice before moves nothing here
  choice_front_ = false;  // update_model starts the press guard when it shows
  double ttl = m["ttl_s"].as_number(0);
  choice_until_ = ttl <= 0 ? 0 : now() + static_cast<uint32_t>(ttl * 1000);
  if (alarm_) {  // as for a question: the alarm rings again once the choice is gone
    dismiss_alarm();
    timer_due_ = true;
  }
}

void App::h_choice_close(const json::Value& m) {
  const std::string& id = m["id"].as_string();
  if (id.empty() || id == choice_id_) clear_choice();
}

bool App::choice_armed(uint32_t pressed_at) const {
  // Counted from when the choice last came to the front: from under a yes/no question, a
  // recording or a battery alert it is as new to the user as when it arrived.
  return choice_front_ && static_cast<int32_t>(pressed_at - choice_since_) >= static_cast<int32_t>(kPromptArmMs);
}

void App::choice_move(int delta, bool wrap) {
  const int n = choice_row_count();
  if (n <= 0) return;
  choice_sel_ = wrap ? ((choice_sel_ + delta) % n + n) % n : std::clamp(choice_sel_ + delta, 0, n - 1);
  const int rows = ui_ ? ui_->choice_rows(model_) : n;
  if (choice_sel_ < choice_first_) choice_first_ = choice_sel_;
  if (choice_sel_ >= choice_first_ + rows) choice_first_ = choice_sel_ - rows + 1;
}

bool App::choice_touch_live() const {
  return profile_.touch_screen && !display_sleeping_ && choice_showing() && model_.screen == Screen::Choice;
}

void App::choice_tap(int x, int y, uint32_t held_ms) {
  if (!choice_touch_live() || !ui_ || !choice_armed(now() - held_ms)) return;
  const int row = ui_->choice_row_hit(model_, x, y);
  if (row < 0) return;
  answer_choice(row);
  update_model();
}

bool App::choice_page_step() {
  if (!choice_touch_live() || !ui_) return false;
  const int rows = ui_->choice_rows(model_), n = choice_row_count();
  if (n <= rows) return false;
  choice_first_ = choice_first_ + rows >= n ? 0 : std::min(n - rows, choice_first_ + rows);
  update_model();
  return true;
}

bool App::choice_page_back() {
  if (!choice_touch_live() || !ui_ || choice_first_ <= 0) return false;
  choice_first_ = std::max(0, choice_first_ - ui_->choice_rows(model_));
  update_model();
  return true;
}

bool App::choice_drag_start() {
  if (!choice_touch_live() || !ui_ || choice_row_count() <= ui_->choice_rows(model_)) return false;
  choice_drag_first_ = choice_first_;
  return true;
}

void App::choice_drag(int dy) {
  if (!choice_touch_live() || !ui_ || choice_drag_first_ < 0) return;
  const int row_h = std::max(1, ui_->choice_row_h(model_));
  const int moved = (dy >= 0 ? dy + row_h / 2 : dy - row_h / 2) / row_h;  // to the nearest row
  const int first = std::clamp(choice_drag_first_ - moved, 0, std::max(0, choice_row_count() - ui_->choice_rows(model_)));
  if (first == choice_first_) return;
  choice_first_ = first;
  update_model();
}

void App::answer_choice(int index) {
  if (choice_id_.empty()) return;
  const bool picked = index >= 0 && index < static_cast<int>(choice_options_.size());
  json::Value reply = proto::message("choice.reply");
  reply.set("id", choice_id_);
  if (picked) reply.set("index", index);
  else reply.set("cancelled", true);
  send(reply);
  set_hint_flash(picked ? tr(i18n::Msg::AnsweredChoice, {choice_options_[static_cast<size_t>(index)]})
                        : std::string(tr(i18n::Msg::Cancelled)));
  clear_choice();
  last_turn_rx_ = now();  // the agent resumes the turn from here
}

void App::clear_choice() {
  choice_id_.clear();
  choice_title_.clear();
  choice_options_.clear();
  choice_sel_ = choice_first_ = 0;
  choice_drag_first_ = -1;  // a drag of the choice before moves nothing here
  choice_until_ = 0;
  choice_front_ = false;
}

void App::h_action(const json::Value& m) {
  json::Value res = proto::message("action.result");
  res.set("id", m["id"]);
  const std::string& name = m["name"].as_string();
  const Action* found = nullptr;
  for (const auto& a : actions_) {
    if (a.name == name) found = &a;
  }
  if (!found || !found->handler) {
    res.set("ok", false).set("error", "unknown action: " + name);
  } else {
    json::Value result = json::Value::object();
    std::string error;
    bool ok = found->handler(m["args"], result, error);
    res.set("ok", ok);
    if (ok) res.set("result", result);
    else res.set("error", error.empty() ? "action failed" : error);
  }
  send(res);
}

void App::h_ping(const json::Value& m) {
  json::Value pong = proto::message("pong");
  pong.set("ts", m["ts"]);
  send(pong);
}

// The hub asks for the diagnostics report, so a user can save one without a USB cable. A log
// longer than kDiagLogBytes keeps its newest part, from the start of a line.
void App::h_diag(const json::Value& m) {
  constexpr size_t kDiagLogBytes = 16 * 1024;
  json::Value out = proto::message("diag");
  if (m["id"].is_string()) out.set("id", m["id"]);
  out.set("report", diag_value());
  std::string text = recent_log ? recent_log() : std::string();
  if (text.size() > kDiagLogBytes) {
    const size_t cut = text.size() - kDiagLogBytes;
    const size_t nl = text.find('\n', cut);
    text.erase(0, nl == std::string::npos ? cut : nl + 1);
  }
  out.set("log", text);
  send(out);
}

// The saved Wi-Fi networks, with a nonce that authorizes one edit of them.
void App::h_wifi(const json::Value& m) {
  json::Value out = proto::message("wifi");
  if (m["id"].is_string()) out.set("id", m["id"]);
  wifi_nonce_.clear();
  if (!paired_ || !hal_.storage) {
    send(out.set("ok", false).set("error", paired_ ? "this device keeps no Wi-Fi networks" : "pair the device first"));
    return;
  }
  add_wifi_networks(out);
  if (!hal_.transport->relayed()) {  // through the phone the list is read-only, as its console is
    uint8_t nonce[16];
    hal_.system->random_bytes(nonce, sizeof(nonce));
    wifi_nonce_ = crypto::base64_encode(nonce, sizeof(nonce));
    wifi_nonce_at_ = now();
    out.set("nonce", wifi_nonce_);
  }
  send(out.set("ok", true));
}

// Changes the order, or forgets a network the device isn't on. Networks are added over USB or
// by phone setup only, so no password ever travels here.
void App::h_wifi_edit(const json::Value& m) {
  json::Value out = proto::message("wifi");
  if (m["id"].is_string()) out.set("id", m["id"]);
  const std::string op = m["op"].as_string(), ssid = m["ssid"].as_string();
  const std::string to = m["to"].is_number() ? std::to_string(m["to"].as_int()) : std::string();
  const std::string nonce = wifi_nonce_;
  wifi_nonce_.clear();  // good for one try
  std::string error;
  if (!paired_ || hal_.transport->relayed() || nonce.empty() || elapsed(now(), wifi_nonce_at_) > kWifiNonceMs ||
      !same_secret(proto::wifi_mac(key_.data(), key_.size(), device_id_, nonce, op, to, ssid), m["mac"].as_string()))
    error = "the change isn't authorized with this device's key";
  else if (ota_ != Ota::Idle) error = "a firmware update is running";
  else if (op != "move" && op != "forget") error = "unknown change";
  else if (op == "forget" && current_wifi && current_wifi() == ssid) error = "the device is on this network; it can't be forgotten from here";
  else {
    const std::string reply = wifi_command(op + " " + quote_arg(ssid) + (op == "move" ? " " + to : std::string()));
    if (reply.rfind("@ok", 0) != 0) error = reply.substr(reply.find(' ') + 1);
  }
  if (error.empty()) {
    add_wifi_networks(out);
    log(LogLevel::Info, "Wi-Fi networks changed by Hermes: " + op);
  } else {
    log(LogLevel::Warn, "Wi-Fi change refused: " + error);
    out.set("error", error);
  }
  send(out.set("ok", error.empty()));
}

void App::h_notice(const json::Value& m) {
  notice_ = m["text"].as_string();
  double ttl = m["ttl_s"].as_number(8);
  notice_until_ = now() + static_cast<uint32_t>(std::max(1.0, ttl) * 1000);
}

void App::h_error(const json::Value& m) {
  const std::string& code = m["code"].as_string();
  std::string message = m["message"].as_string();
  log(LogLevel::Error, "server error " + code + ": " + message);
  if (code == "auth_failed" || code == "bad_token" || code == "protocol") {
    // Retrying immediately cannot help; surface it and back off hard.
    fatal_ = message.empty() ? code : message;
    backoff_ = static_cast<int>(kBackoffSteps) - 1;
  } else {
    notice_ = message.empty() ? code : message;
    notice_until_ = now() + 8000;
  }
}

// --------------------------------------------------------------------------
// Input

void App::on_button(Button button, bool pressed, bool touch) {
  if (ui_ && bench_ == Bench::None) ui_->mark_input();
  if (!wifi_setup_text_.empty()) {
    if (button == Button::Cancel && !pressed) close_wifi_setup();
    return;
  }
  if (phone_pairing_) {
    if (button == Button::Cancel && !pressed) close_phone_pairing();
    return;
  }
  const auto bit = static_cast<uint8_t>(1u << static_cast<unsigned>(button));
  // What a widget page left open showed at rest, before this press ends the rest: a widget's
  // index, -2 for the clock face's turn, -1 when not resting.
  const int rest_face = !(clock_showing_ && widgets_open()) ? -1
                        : model_.screen == Screen::Widget   ? model_.widget_index
                                                            : -2;
  // A double press of the TALK key goes home. Nothing waits for it: the first press does what it
  // always does, and the second, if it comes in time, undoes that and leaves. A press that only
  // wakes the screen or dismisses the alarm starts none, so a quick press-and-hold after it still
  // talks. The menu and the profile grid keep TALK as their select key, and a question on screen
  // keeps its answers.
  const bool talk_key = button == Button::Talk && pressed && !touch;
  if (talk_key) {
    const bool second = talk_key_armed_ && now() - talk_key_at_ <= kDoublePressMs;
    talk_key_armed_ = false;
    if (second && double_home_ && !alarm_ && !settings_open() && !grid_keys_live() &&
        !prompt_showing()) {  // the alarm takes the press
      wake_buttons_ |= bit;  // its release does nothing
      go_home();
      return;
    }
  }
  if (pressed && wake_display()) {
    // With wake_talk, the TALK key that lights the screen goes on to talk, as on a lit screen. A
    // face-down gadget, the alarm, a question, the menu, or no Hermes to talk to: it only wakes.
    const bool talk_now = talk_key && wake_talk_ && !face_down_ && !alarm_ && can_talk() && !prompt_showing() &&
                          !settings_open() && !cancel_held_;
    if (!talk_now) {
      wake_buttons_ |= bit;
      return;
    }
  }
  if (wake_buttons_ & bit) {
    if (!pressed) wake_buttons_ &= static_cast<uint8_t>(~bit);
    return;
  }
  // A press closes the low battery alert and then does what it always does.
  if (pressed) {
    mark_reply_read();  // what was on screen, before a notice over the reply closes
    close_notices_for_input();
  }
  // The alarm: a press dismisses it, and its release is swallowed above, so nothing records.
  if (alarm_ && model_.screen == Screen::Alarm && pressed) {
    dismiss_alarm();
    wake_buttons_ |= bit;
    return;
  }
  if (button == Button::Talk) {
    talk_held_ = pressed;
    if (pressed) talk_down_at_ = now();
  }
  // A press that answers a question or selects in the menu or the grid is never the first of a double
  // press: a quick second one would cancel the turn the answer resumed, leave the menu it closed, or
  // undo the profile it picked.
  if (talk_key && !settings_chord_fired_ && !settings_open() && !grid_keys_live() && !prompt_showing()) {
    talk_key_armed_ = true;  // the first of a double press, perhaps
    talk_key_at_ = now();
  }
  if (settings_chord_fired_) {
    if (button == Button::Cancel) cancel_held_ = pressed;
    if (!talk_held_ && !cancel_held_) settings_chord_fired_ = false;
    return;
  }
  if (settings_open()) {
    if (button == Button::Cancel) {
      cancel_held_ = pressed;
      if (pressed) cancel_down_at_ = now();
    }
    if (!(talk_held_ && cancel_held_)) settings_input(button, pressed);
    update_model();
    return;
  }
  // The camera screen owns the input: a tap (a TALK key press too) is the trigger,
  // a swipe down's CANCEL release leaves. Nothing records here.
  if (camera_open_) {
    if (button == Button::Cancel) {
      if (pressed) {
        cancel_held_ = true;
        cancel_down_at_ = now();
        cancel_long_fired_ = false;
        camera_touch_at_ = now();
      } else if (cancel_held_) {
        cancel_held_ = false;
        if (!cancel_long_fired_) close_camera();
      }
      return;
    }
    if (button == Button::Talk && pressed) camera_tap();
    return;
  }
  switch (button) {
    case Button::Talk:
      if (pressed) {
        if (cancel_held_) return;  // wait for the local settings chord
        // Before the connection check: a recording held through a lost connection still ends.
        if (mode_ == Mode::Listening) {
          if (hands_free_) finish_listening();
          return;
        }
        if (wifi_wait_showing() && on_wifi_next) {
          set_hint_flash(tr(i18n::Msg::WifiTryingNext));
          on_wifi_next();
          return;
        }
        if (!can_talk()) {
          set_hint_flash(tr(phase_ == Phase::Online ? i18n::Msg::ApprovePairingFirst : i18n::Msg::NotConnected));
          return;
        }
        if (prompt_showing()) {
          if (choice_showing()) {  // TALK picks the highlighted answer; a touch picks by its place
            if (!touch && choice_keys() && choice_armed(now())) answer_choice(choice_sel_);
          } else if (prompt_armed(now())) answer_prompt(true);
          break;
        }
        if (grid_keys_live()) break;  // TALK picks a cell on release, as in the menu, and never records here
        start_listening(talk_mode_ == TalkMode::Tap);
      } else if (mode_ == Mode::Listening && !hands_free_) {
        if (now() - mode_since_ < kMinUtteranceMs) {
          cancel_listening("too short");
          set_hint_flash(profile_.touch_screen && touch_talk_ ? std::string(tr(i18n::Msg::HoldScreenWhileSpeaking))
                                               : tr(i18n::Msg::HoldButtonWhileSpeaking, {control(profile_.talk_label)}));
        } else {
          end_held_recording();
        }
      } else if (grid_keys_live()) {
        profile_choose(profile_sel_);
      }
      break;
    case Button::Cancel:
      // Short press acts on release; holding past kNewSessionHoldMs starts a new session
      // instead (fired from tick(), so the user gets feedback without letting go).
      if (pressed) {
        cancel_held_ = true;
        cancel_down_at_ = now();
        cancel_long_fired_ = false;
        if (talk_held_ && mode_ == Mode::Listening) cancel_listening("cancelled");
        return;
      }
      if (!cancel_held_) return;
      cancel_held_ = false;
      if (cancel_long_fired_) return;
      if (choice_showing()) {
        // Without Up/Down or touch, CANCEL steps through the answers; the last row cancels.
        if (choice_steps() && !touch) choice_move(+1, true);
        else if (choice_armed(cancel_down_at_)) answer_choice(-1);
      } else if (prompt_showing()) {
        if (prompt_armed(cancel_down_at_)) answer_prompt(false);
      } else if (mode_ == Mode::Listening) cancel_listening("cancelled");
      else if (overlay_ != Overlay::None) dismiss_overlay();
      else if (mode_ == Mode::Thinking || mode_ == Mode::Responding) cancel_turn();
      else if (interpret_ && can_talk()) send(proto::message("interpret.flip"));  // the other one speaks next
      else if (dashboard_ready_ && paired_) {
        overlay_ = Overlay::Dashboard;
        overlay_until_ = 0;
        dash_scroll_ = 0;
        page_at_ = now() + page_dwell_ms();
      }
      if (hint_countdown_) hint_flash_until_ = now();
      break;
    case Button::Up:
    case Button::Down:
      if (!pressed) break;
      if (choice_showing()) choice_move(button == Button::Up ? -1 : +1, false);
      if (prompt_showing()) break;
      if (grid_keys_live()) {
        profile_move(button == Button::Up ? -1 : +1);
        break;
      }
      if (show_reply_text()) return;
      // DOWN on the Ready screen opens the widgets, and the two page them; UP there still
      // brings the last reply back.
      if (widgets_open()) {
        // At rest the screen showed another widget than the one left: page from the one seen.
        // On the clock face's turn the press only brings the page back.
        if (rest_face == -2) break;
        if (rest_face >= 0) widget_index_ = rest_face;
        widget_step(button == Button::Down ? 1 : -1);
        break;
      }
      if (button == Button::Down && open_widgets()) break;
      page_at_ = now() + kManualScrollPauseMs;
      if (mode_ == Mode::Idle && overlay_ == Overlay::None && !reply_.empty() &&
          static_cast<int32_t>(reply_until_ - now()) <= 0) {
        reply_until_ = now() + kReplyLingerMs;  // first press brings the last reply back
        scroll_ = 0;
        page_at_ = now() + page_dwell_ms();
      } else {
        scroll_body(button == Button::Up ? -1 : +1);
        if (mode_ == Mode::Idle) reply_until_ = now() + kReplyLingerMs;
      }
      break;
  }
  update_model();
}

void App::start_listening(bool hands_free) {
  phone_recording_ = 0;
  stop_playback();
  dismiss_overlay();
  if (alarm_) dismiss_alarm();
  if (!hal_.mic || !hal_.mic->start(profile_.mic_rate)) {
    set_hint_flash(tr(i18n::Msg::MicUnavailable));
    return;
  }
  // Talking over a recording still uploading replaces it: the hub drops its part first.
  if (rec_on_) cancel_upload("replaced");
  end_expression();
  hands_free_ = hands_free;
  mic_stream_ = static_cast<uint8_t>(mic_stream_ % 250 + 1);
  mic_seq_ = 0;
  mic_unsent_ = 0;
  mic_pending_.clear();
  mic_pending_.reserve(mic_frame_samples());
  request_id_ = next_id('a');
  level_ = 0;
  Vad::Config vc;
  vc.sample_rate = profile_.mic_rate;
  vc.min_threshold = profile_.vad_min_rms;  // the board's microphone level
  vad_.reset(vc);
  vad_held_ = false;  // a new utterance starts undecided, whatever the last key did
  rec_on_ = rec_.ready();
  rec_.clear();
  rec_done_ = rec_deadline_ = false;
  rec_resends_ = 0;
  rec_backlog_ms_ = 0;
  rec_started_at_ = now();
  rec_interpret_ = interpret_;
  // Buffered, a start that didn't go leaves the recording held: tick() sends it all on a new stream.
  rec_live_ = send_audio_start();
  mode_ = Mode::Listening;
  mode_since_ = now();
  reply_.clear();
  status_.clear();
  user_echo_.clear();
  scroll_ = -1;
}

size_t App::mic_frame_samples() const {
  return std::max<size_t>(1, static_cast<size_t>(profile_.mic_rate) * kMicFrameMs / 1000);
}

// The frame built so far (all of it, or the part left at the end) as one binary message.
void App::send_mic_frame() {
  if (mic_pending_.empty()) return;
  frame_buf_.resize(proto::kBinaryHeader + mic_pending_.size() * 2);
  proto::write_binary_header(frame_buf_.data(), proto::Channel::Audio, mic_stream_, mic_seq_++);
  std::memcpy(frame_buf_.data() + proto::kBinaryHeader, mic_pending_.data(), mic_pending_.size() * 2);
  if (!hal_.transport->send_binary(frame_buf_.data(), frame_buf_.size())) ++mic_unsent_;
  mic_pending_.clear();
}

void App::finish_listening() {
  if (cancel_revoked_recording()) return;
  phone_recording_ = 0;
  talk_key_armed_ = false;  // a recording on its way to Hermes is not one a second press can take back
  if (hal_.mic) hal_.mic->stop();
  if (rec_on_) {
    // audio.end goes once the link has taken all of the recording (pump_recording).
    rec_done_ = true;
    rec_duration_ms_ = now() - mode_since_;
    mode_ = Mode::Thinking;
    mode_since_ = now();
    last_turn_rx_ = now();
    status_ = tr(i18n::Msg::Sending);
    if (!rec_live_) {
      rec_deadline_ = true;
      rec_wait_until_ = now() + kRecordingWaitMs;
    }
    pump_recording();
    return;
  }
  send_mic_frame();  // the last part frame, before audio.end
  json::Value end = proto::message("audio.end");
  end.set("id", request_id_).set("stream", mic_stream_).set("duration_ms", now() - mode_since_);
  if (mic_unsent_)
    log(LogLevel::Warn, "recording: " + std::to_string(mic_unsent_) + " of " + std::to_string(mic_seq_) +
                            " audio frames not sent, the link couldn't keep up");
  rec_stats_.any = true;
  rec_stats_.last_ms = now() - mode_since_;
  rec_stats_.last_unsent = mic_unsent_;
  rec_stats_.last_backlog_ms = rec_stats_.last_resends = 0;
  if (!send(end)) {
    // Hermes would wait for the rest of the recording and never answer.
    mode_ = Mode::Idle;
    mode_since_ = now();
    notice_ = tr(i18n::Msg::CouldntSendRecording);
    notice_until_ = now() + 8000;
    return;
  }
  mode_ = Mode::Thinking;
  mode_since_ = now();
  last_turn_rx_ = now();
  turn_started_ = false;
  status_ = tr(i18n::Msg::Sending);
}

// A held recording the microphone heard no speech in is not sent, on a board that asks for it
// (DeviceProfile::drop_silent_recordings): a speech-to-text model makes words out of silence
// ("Thank you."), and Hermes would answer them. Speech is what tap mode calls speech: 200 ms
// above the board's floor. A recording with less audio than that (a port that delivered little
// or nothing) could not have held it, and goes as before.
void App::end_held_recording() {
  if (profile_.drop_silent_recordings && vad_.heard_ms() >= Vad::kMinSpeechMs && !vad_.spoke()) {
    cancel_listening("no speech");
    set_hint_flash(tr(i18n::Msg::DidntHearAnything));
    return;
  }
  finish_listening();
}

// Check the live grant even if the disconnect event was dropped or the
// phone has already reconnected. Never replay a release on a later turn.
bool App::cancel_revoked_recording() {
  if (!phone_recording_ || mode_ != Mode::Listening ||
      (phone_authorized && phone_authorized(phone_recording_))) return false;
  talk_held_ = talk_key_armed_ = false;
  mic_pending_.clear();
  cancel_listening("phone disconnected");
  update_model();
  return true;
}

void App::cancel_listening(std::string_view why) {
  phone_recording_ = 0;
  if (hal_.mic) hal_.mic->stop();
  discard_recording();
  json::Value c = proto::message("audio.cancel");
  c.set("id", request_id_).set("stream", mic_stream_).set("reason", why);
  send(c);
  mode_ = Mode::Idle;
  mode_since_ = now();
}

void App::go_home() {
  wake_display();
  close_camera();
  if (mode_ == Mode::Listening) cancel_listening("cancelled");
  if (rec_on_) cancel_upload("cancelled");  // a finished recording still uploading goes with the turn
  // Leaving the bot stops it: a reply on its way, or one the first press talked over.
  if (mode_ != Mode::Idle || (!active_turn_.empty() && !turn_done_)) {
    stop_playback();
    send(proto::message("cancel"));
    turn_done_ = true;
    mode_ = Mode::Idle;
    mode_since_ = now();
  }
  dismiss_overlay();
  hint_flash_.clear();  // "Hold TALK while speaking" from the first press
  reply_until_ = now();  // Ready, not the last reply
  reply_shown_ = false;
  scroll_ = -1;
  for (size_t i = 0; i < agent_profiles_.size(); ++i) {
    if (agent_profiles_[i].id != "default") continue;
    if (agent_profile_ != "default") select_agent_profile(i);
    break;
  }
  update_model();
}

// --------------------------------------------------------------------------
// The recording buffer (docs/architecture.md#the-recording-buffer)

bool App::send_audio_start() {
  json::Value start = proto::message("audio.start");
  start.set("id", request_id_)
      .set("stream", mic_stream_)
      .set("rate", profile_.mic_rate)
      .set("format", "pcm16")
      .set("mode", hands_free_ ? "tap" : "hold");
  // Sent again after a lost connection: how long ago it began. Hermes may ignore it.
  if (rec_resends_) start.set("resent", rec_resends_).set("age_ms", now() - rec_started_at_);
  // Said to be translated, whenever it arrives: Hermes never answers it (interpreter mode).
  if (rec_interpret_) start.set("interpret", true);
  return send(start);
}

// Sends what the link takes now, in 40 ms frames; a part frame only once the recording ended.
// Then audio.end, which hands the recording to Hermes.
void App::pump_recording() {
  if (!rec_on_ || !rec_live_ || !transport_active_) return;
  const size_t chunk = mic_frame_samples() * 2;
  while (rec_.unsent() >= chunk || (rec_done_ && rec_.unsent())) {
    const size_t n = std::min(chunk, rec_.unsent());
    frame_buf_.resize(proto::kBinaryHeader + n);
    proto::write_binary_header(frame_buf_.data(), proto::Channel::Audio, mic_stream_, mic_seq_);
    std::memcpy(frame_buf_.data() + proto::kBinaryHeader, rec_.next(), n);
    if (!hal_.transport->send_binary(frame_buf_.data(), frame_buf_.size())) return;  // full: next tick
    ++mic_seq_;
    rec_.advance(n);
  }
  if (!rec_done_ || rec_.unsent()) return;
  json::Value end = proto::message("audio.end");
  end.set("id", request_id_).set("stream", mic_stream_).set("duration_ms", rec_duration_ms_);
  if (!send(end)) return;  // tried again next tick; a lost connection holds the recording
  turn_started_ = false;  // as finish_listening(): Hermes's answer to this request is a new turn
  rec_stats_.any = true;
  rec_stats_.last_ms = rec_duration_ms_;
  rec_stats_.last_unsent = mic_unsent_;
  rec_stats_.last_backlog_ms = rec_backlog_ms_;
  rec_stats_.last_resends = rec_resends_;
  if (rec_resends_) ++rec_stats_.resent;
  // One line per recording: enough to tell a slow link (backlog) from a lost one (sent again).
  log(mic_unsent_ ? LogLevel::Warn : LogLevel::Info,
      "recording: " + std::to_string(rec_duration_ms_) + " ms, " + std::to_string(mic_unsent_) +
          " frames lost (past the buffer), link backlog peaked at " + std::to_string(rec_backlog_ms_) + " ms" +
          (rec_resends_ ? ", sent again " + std::to_string(rec_resends_) + "x after a lost connection" : ""));
  rec_on_ = false;
  rec_.clear();
  last_turn_rx_ = now();  // Hermes's time to answer starts now
}

// Online again with a held recording: all of it on a new stream, then on as before.
void App::resend_recording() {
  mic_stream_ = static_cast<uint8_t>(mic_stream_ % 250 + 1);
  mic_seq_ = 0;
  rec_.rewind();
  ++rec_resends_;
  if (!send_audio_start()) return;
  rec_live_ = true;
  log(LogLevel::Info, "online again: sending the held recording (" + std::to_string(rec_.size() / 2 * 1000 /
                                                                                   profile_.mic_rate) + " ms)");
  if (rec_done_) status_ = tr(i18n::Msg::Sending);
  pump_recording();
}

// A recording not all sent: the hub drops what it has of it, and the device the rest.
void App::cancel_upload(std::string_view why) {
  if (rec_on_ && rec_live_) {
    json::Value c = proto::message("audio.cancel");
    c.set("id", request_id_).set("stream", mic_stream_).set("reason", why);
    send(c);
  }
  discard_recording();
}

void App::discard_recording() {
  rec_on_ = rec_live_ = rec_done_ = rec_deadline_ = false;
  rec_.clear();
}

void App::start_new_session() {
  if (!can_talk()) {
    set_hint_flash(tr(i18n::Msg::NotConnected));
    return;
  }
  if (mode_ == Mode::Listening) cancel_listening("new session");
  // A finished recording still uploading belongs to the old session: it must not follow session.new.
  if (rec_on_) cancel_upload("new session");
  stop_playback();
  dismiss_overlay();
  close_camera();
  clear_prompt();
  answer_choice(-1);
  // In interpreter mode the hold asks to leave it; a new session is never asked for from the mode.
  send(proto::message(interpret_ ? "interpret.stop" : "session.new"));
  end_expression();
  reply_.clear();
  user_echo_.clear();
  status_ = tr(interpret_ ? i18n::Msg::InterpreterOff : i18n::Msg::StartingNewSession);
  scroll_ = -1;
  mode_ = Mode::Thinking;
  mode_since_ = now();
  last_turn_rx_ = now();
  turn_started_ = false;
  set_hint_flash(tr(interpret_ ? i18n::Msg::InterpreterOff : i18n::Msg::NewSession));
}

void App::cancel_turn() {
  stop_playback();
  if (rec_on_) {
    // Not all of the recording went yet, so Hermes has no turn to cancel: drop the upload.
    cancel_upload("cancelled");
  } else {
    send(proto::message("cancel"));
  }
  mode_ = Mode::Idle;
  mode_since_ = now();
  set_hint_flash(tr(i18n::Msg::Cancelled));
}

void App::on_mic_samples(const int16_t* samples, size_t count) {
  if (hardware_check_ == HardwareCheck::Microphone) {
    // tick() draws it: a redraw per chunk can take longer than the chunk. Until then keep the loudest,
    // or a short sound between two redraws would never show.
    const uint8_t level = level_percent(rms(samples, count));
    level_ = level_drawn_ ? level : std::max(level_, level);
    level_drawn_ = false;
    return;
  }
  if (mode_ != Mode::Listening || count == 0 || cancel_revoked_recording()) return;
  level_ = level_percent(rms(samples, count));
  if (rec_on_) {
    const size_t dropped = count - rec_.append(samples, count);
    if (dropped) mic_unsent_ += static_cast<uint32_t>((dropped + mic_frame_samples() - 1) / mic_frame_samples());
    pump_recording();
    // How far the link fell behind (on a live connection: a held recording waits by design).
    if (rec_live_)
      rec_backlog_ms_ = std::max(rec_backlog_ms_, static_cast<uint32_t>(rec_.unsent() / 2 * 1000 / profile_.mic_rate));
  }
  size_t off = rec_on_ ? count : 0;
  const size_t frame = mic_frame_samples();
  while (off < count) {
    // Fills the frame being built; a full one goes.
    const size_t n = std::min(frame - mic_pending_.size(), count - off);
    mic_pending_.insert(mic_pending_.end(), samples + off, samples + off + n);
    off += n;
    if (mic_pending_.size() == frame) send_mic_frame();
  }
  // A held recording ends with the button; on a board that drops silent ones, the detector
  // only notes whether anyone spoke. The other boards skip its filter in hold mode.
  if (!hands_free_ && !profile_.drop_silent_recordings) return;
  // Held by the port (see App::hold_end_of_speech): the pause is a decision in
  // progress, not the end of the utterance.
  if (vad_held_) return;
  const Vad::Result r = vad_.feed(samples, count);
  if (hands_free_) {
    if (r == Vad::Result::EndOfSpeech) {
      finish_listening();
      update_model();
    } else if (r == Vad::Result::NoSpeech) {
      cancel_listening("no speech");
      set_hint_flash(tr(i18n::Msg::DidntHearAnything));
      update_model();
    }
  }
}

void App::submit_text(std::string_view text) {
  // Capture and buffered retries own the mode and request ID until audio.end.
  if (recording_unsent()) return;
  close_setup_screens();
  wake_display();
  if (settings_open()) close_settings();
  std::string t = trim(text);
  if (t.empty()) return;
  if (!can_talk()) {
    set_hint_flash(tr(i18n::Msg::NotConnected));
    update_model();
    return;
  }
  stop_playback();
  dismiss_overlay();
  end_expression();
  request_id_ = next_id('t');
  json::Value msg = proto::message("text");
  msg.set("id", request_id_).set("text", t);
  if (interpret_) msg.set("interpret", true);
  send(msg);
  user_echo_ = t;
  reply_.clear();
  status_ = tr(i18n::Msg::Sending);
  scroll_ = -1;
  mode_ = Mode::Thinking;
  mode_since_ = now();
  last_turn_rx_ = now();
  turn_started_ = false;
  update_model();
}

void App::scroll_body(int delta) {
  if (overlay_ == Overlay::Dashboard) {
    if (!ui_) return;
    const int max_first = std::max(0, static_cast<int>(dash_rows_.size()) - ui_->dash_rows());
    dash_scroll_ = std::max(0, std::min(max_first, dash_scroll_ + delta));
    return;
  }
  const bool card = overlay_ == Overlay::Card;
  if (card && ui_ && model_.screen == Screen::Card && Ui::card_rich(model_)) {
    const int max_first = std::max(0, ui_->card_lines(model_) - ui_->card_rows(model_));
    card_scroll_ = std::max(0, std::min(max_first, card_scroll_ + delta));
    return;
  }
  const std::string& body = card ? card_body_ : reply_;
  if (body.empty() || !ui_) return;
  int& pos = card ? card_scroll_ : scroll_;
  int total = static_cast<int>(wrap_text(body, ui_->body_cols(model_)).size());
  int max_first = std::max(0, total - ui_->body_rows(model_));
  int cur = pos < 0 ? max_first : std::min(pos, max_first);
  pos = std::max(0, std::min(max_first, cur + delta));
}

uint32_t App::page_dwell_ms() const {
  int rows = ui_ ? ui_->layout().body_rows : 8;
  return std::max<uint32_t>(3000, static_cast<uint32_t>(rows) * kPageLineMs);
}

bool App::turn_page() {
  // Only text screens that are read from the top page; a streaming reply stays pinned to its end.
  if (!ui_ || model_.hero) return false;
  if (model_.screen == Screen::Dashboard) {
    // A dashboard longer than the screen cycles through its pages, back to the top.
    const int rows = ui_->dash_rows(), total = static_cast<int>(dash_rows_.size());
    if (total <= rows) return false;
    dash_scroll_ = dash_scroll_ >= total - rows ? 0 : std::min(total - rows, dash_scroll_ + std::max(1, rows - 1));
    return true;
  }
  if (model_.screen == Screen::Card && Ui::card_rich(model_)) {
    // A structured card pages through its lines and list rows; a code has nothing to page.
    const int rows = ui_->card_rows(model_);
    const int max_first = model_.card_qr ? 0 : std::max(0, ui_->card_lines(model_) - rows);
    if (card_scroll_ >= max_first) return false;
    card_scroll_ = std::min(max_first, card_scroll_ + std::max(1, rows - 1));
    const uint32_t t = now();
    if (overlay_until_ && static_cast<int32_t>(overlay_until_ - t) < static_cast<int32_t>(page_dwell_ms()))
      overlay_until_ = t + page_dwell_ms();  // let the last page be read
    return true;
  }
  int* pos = nullptr;
  const std::string* body = nullptr;
  if (model_.screen == Screen::Card) {
    pos = &card_scroll_;
    body = &card_body_;
  } else if ((model_.screen == Screen::Responding || model_.screen == Screen::Ready) && scroll_ >= 0) {
    pos = &scroll_;
    body = &reply_;
  }
  if (!pos) return false;
  const int rows = ui_->body_rows(model_);
  const int total = static_cast<int>(wrap_text(*body, ui_->body_cols(model_)).size());
  const int max_first = std::max(0, total - rows);
  if (*pos >= max_first) return false;
  *pos = std::min(max_first, *pos + std::max(1, rows - 1));  // keep one line of context
  const uint32_t t = now();
  if (mode_ == Mode::Idle && model_.screen == Screen::Ready) reply_until_ = t + kReplyLingerMs;
  if (model_.screen == Screen::Card && overlay_until_ && static_cast<int32_t>(overlay_until_ - t) < static_cast<int32_t>(page_dwell_ms())) {
    overlay_until_ = t + page_dwell_ms();  // let the last page be read
  }
  return true;
}

void App::dismiss_overlay() {
  if (overlay_ == Overlay::None) return;
  overlay_ = Overlay::None;
  image_stream_ = -1;
  if (ui_) ui_->invalidate();
}

void App::set_hint_flash(std::string text) {
  hint_flash_ = std::move(text);
  hint_flash_until_ = now() + 2500;
  hint_countdown_ = false;
}

// --------------------------------------------------------------------------
// Telemetry & events

void App::set_sensor(std::string_view name, double value) {
  for (auto& s : sensors_) {
    if (s.first == name) {
      if (s.second != value) {
        s.second = value;
        sensors_dirty_ = true;
      }
      return;
    }
  }
  sensors_.emplace_back(std::string(name), value);
  sensors_dirty_ = true;
}

void App::flush_sensors() {
  if (!sensors_dirty_ || phase_ != Phase::Online) return;
  if (now() - sensors_sent_ < kSensorIntervalMs) return;
  json::Value s = json::Value::object();
  for (const auto& kv : sensors_) s.set(kv.first, kv.second);
  if (hal_.power) {
    s.set("power_available", power_status_ ? 1 : 0);
    for (const char* key : {"battery_present", "battery_mv", "battery_percent", "charging", "external_power"})
      s.set(key, json::Value());
    if (power_status_) {
      const auto& p = *power_status_;
      if (p.battery_present) s.set("battery_present", *p.battery_present ? 1 : 0);
      if (p.battery_mv) s.set("battery_mv", *p.battery_mv);
      if (p.battery_percent) s.set("battery_percent", *p.battery_percent);
      if (p.charging) s.set("charging", *p.charging ? 1 : 0);
      if (p.external_power) s.set("external_power", *p.external_power ? 1 : 0);
    }
  }
  json::Value msg = proto::message("state");
  msg.set("sensors", s);
  send(msg);
  sensors_dirty_ = false;
  sensors_sent_ = now();
}

void App::flush_display_state() {
  // Not rate limited: Hermes holds back screen updates while it is dark and sends
  // the latest as soon as it lights up.
  if (phase_ != Phase::Online || display_sleeping_ == display_sleep_sent_) return;
  json::Value msg = proto::message("state");
  msg.set("display_sleeping", display_sleeping_);
  send(msg);
  display_sleep_sent_ = display_sleeping_;
}

void App::emit_event(std::string_view name, json::Value data, bool notify_agent) {
  if (phase_ != Phase::Online) {
    log(LogLevel::Warn, "event dropped while offline: " + std::string(name));
    return;
  }
  json::Value msg = proto::message("event");
  msg.set("name", name).set("data", std::move(data)).set("notify", notify_agent);
  send(msg);
}

// --------------------------------------------------------------------------
// Firmware updates
//
// offer (size, SHA-256) -> ready (a fresh nonce) -> begin (the server's MAC over
// nonce, SHA-256 and size, keyed with this device's key) -> binary chunks, each
// 16 KB acknowledged -> end. The device checks the size, the SHA-256 and (through
// the port) the image itself before it switches, and only the holder of its key
// can authorize an image.

bool App::ota_busy() const { return ota_ == Ota::Offered || ota_ == Ota::Receiving; }

void App::ota_reset() {
  ota_ = Ota::Idle;
  ota_nonce_.clear();
  ota_sha_.clear();
  ota_version_.clear();
  ota_size_ = ota_received_ = ota_acked_ = 0;
  ota_hash_ = crypto::Sha256();
}

void App::ota_fail(std::string_view code, std::string_view message) {
  if (ota_ == Ota::Receiving) hal_.updater->abort();
  ota_reset();
  json::Value err = proto::message("ota.error");
  err.set("code", code).set("message", message);
  send(err);
  log(LogLevel::Warn, std::string("firmware update failed: ") + std::string(message));
  notice_ = tr(i18n::Msg::UpdateFailed, {message});
  notice_until_ = now() + 10000;
}

void App::h_ota_offer(const json::Value& m) {
  // An offer holds the current link before ota.begin authenticates the image.
  // A relay must never be able to keep the device from switching to Wi-Fi.
  if (hal_.transport->relayed()) {
    json::Value err = proto::message("ota.error");
    err.set("code", "unsupported").set("message", "connect over Wi-Fi to install updates");
    send(err);
    return;
  }
  if (!hal_.updater) {
    ota_fail("unsupported", "this device can't install updates over the air");
    return;
  }
  if (ota_busy()) {  // a new offer replaces one in progress
    if (ota_ == Ota::Receiving) hal_.updater->abort();
    ota_reset();
  }
  const int64_t size = m["size"].as_int(0);
  const std::string sha = lower(m["sha256"].as_string());
  const int64_t stream = m["stream"].as_int(0);
  if (size <= 0 || sha.size() != 64 || sha.find_first_not_of("0123456789abcdef") != std::string::npos ||
      stream < 1 || stream > 255) {
    ota_fail("bad_offer", "an offer needs size, sha256 and stream");
    return;
  }
  if (static_cast<uint64_t>(size) > hal_.updater->capacity()) {
    ota_fail("too_large", "the image is " + std::to_string(size) + " bytes; the update slot holds " +
                              std::to_string(hal_.updater->capacity()));
    return;
  }
  uint8_t nonce[16];
  hal_.system->random_bytes(nonce, sizeof(nonce));
  ota_ = Ota::Offered;
  ota_nonce_ = crypto::base64_encode(nonce, sizeof(nonce));
  ota_size_ = static_cast<size_t>(size);
  ota_sha_ = sha;
  ota_version_ = m["version"].as_string();
  ota_stream_ = static_cast<uint8_t>(stream);
  ota_last_rx_ = now();
  json::Value ready = proto::message("ota.ready");
  ready.set("nonce", ota_nonce_);
  send(ready);
}

void App::h_ota_begin(const json::Value& m) {
  if (ota_ != Ota::Offered) {
    ota_fail("no_offer", "ota.begin came without an offer");
    return;
  }
  const std::string want = proto::ota_mac(key_.data(), key_.size(), device_id_, ota_nonce_, ota_sha_, ota_size_);
  if (!same_secret(want, m["mac"].as_string())) {
    ota_fail("unauthorized", "the update isn't authorized with this device's key");
    return;
  }
  std::string error;
  if (!hal_.updater->begin(ota_size_, error)) {
    ota_fail("flash", error.empty() ? "can't prepare the update slot" : error);
    return;
  }
  ota_ = Ota::Receiving;
  if (alarm_) dismiss_alarm();  // the Updating screen and its hint must show; no beep over the install
  close_setup_screens();
  close_settings();
  ota_received_ = ota_acked_ = 0;
  ota_seq_ = 0;
  ota_hash_ = crypto::Sha256();
  ota_last_rx_ = now();
  stop_playback();
  json::Value ack = proto::message("ota.ack");
  ack.set("offset", 0);
  send(ack);
  log(LogLevel::Info, "installing firmware " + ota_version_ + " (" + std::to_string(ota_size_) + " bytes)");
}

void App::ota_chunk(uint8_t stream, uint16_t seq, const uint8_t* data, size_t len) {
  if (ota_ != Ota::Receiving || stream != ota_stream_) return;
  if (seq != ota_seq_) {
    ota_fail("sequence", "a chunk of the image went missing");
    return;
  }
  ++ota_seq_;
  if (len > ota_size_ - ota_received_) {
    ota_fail("size", "more data than the offer said");
    return;
  }
  std::string error;
  if (!hal_.updater->write(data, len, error)) {
    ota_fail("flash", error.empty() ? "writing the update failed" : error);
    return;
  }
  ota_hash_.update(data, len);
  ota_received_ += len;
  ota_last_rx_ = now();
  if (ota_received_ - ota_acked_ >= kOtaAckBytes || ota_received_ == ota_size_) {
    ota_acked_ = ota_received_;
    json::Value ack = proto::message("ota.ack");
    ack.set("offset", ota_received_);
    send(ack);
    update_model();
  }
}

void App::h_ota_end(const json::Value&) {
  if (ota_ != Ota::Receiving) {
    ota_fail("no_update", "ota.end came without an update in progress");
    return;
  }
  if (ota_received_ != ota_size_) {
    ota_fail("size", "received " + std::to_string(ota_received_) + " of " + std::to_string(ota_size_) + " bytes");
    return;
  }
  crypto::Digest digest = ota_hash_.finish();
  if (crypto::hex(digest.data(), digest.size()) != ota_sha_) {
    ota_fail("checksum", "the image doesn't match its SHA-256");
    return;
  }
  std::string error;
  if (!hal_.updater->finish(error)) {
    ota_fail("invalid", error.empty() ? "the image was rejected" : error);
    return;
  }
  json::Value done = proto::message("ota.done");
  done.set("version", ota_version_);
  send(done);
  log(LogLevel::Info, "firmware " + ota_version_ + " installed; restarting into it");
  ota_ = Ota::Restarting;
  ota_restart_at_ = now() + kOtaRestartMs;
}

void App::h_ota_abort(const json::Value&) {
  if (!ota_busy()) return;
  if (ota_ == Ota::Receiving) hal_.updater->abort();
  ota_reset();
  log(LogLevel::Info, "firmware update cancelled by the server");
}

// --------------------------------------------------------------------------
// Main loop

void App::tick() {
  cancel_revoked_recording();
  const uint32_t t = now();
  power_tick();
  motion_tick();
  clock_tick();
  settings_tick();
  camera_tick();
  phone_tick();

  if (phase_ == Phase::Boot && static_cast<int32_t>(t - boot_until_) >= 0) {
    phase_ = network_up_ ? Phase::Connecting : Phase::NoNetwork;
    phase_since_ = t;
    if (network_up_) {
      reconnect_pending_ = true;
      reconnect_at_ = t;
    }
    update_model();
  }

  if (reconnect_pending_ && network_up_ && static_cast<int32_t>(t - reconnect_at_) >= 0) {
    if (!waiting_for_tunnel()) {
      connect_now();
    } else if (phase_ == Phase::NoNetwork) {
      // On Wi-Fi, waiting for the tailnet: the connecting screen says so (update_model).
      phase_ = Phase::Connecting;
      phase_since_ = t;
      update_model();
    }
  }

  if (phase_ == Phase::Connecting && !reconnect_pending_ && elapsed(t, phase_since_) > kConnectTimeoutMs) {
    hal_.transport->close();
    drop_session("connect timeout");
    update_model();
  } else if (phase_ == Phase::Handshake && elapsed(t, phase_since_) > kHandshakeTimeoutMs) {
    hal_.transport->close();
    drop_session("handshake timeout");
    update_model();
  } else if (phase_ == Phase::Online && elapsed(t, last_rx_) > 3 * heartbeat_ms_) {
    hal_.transport->close();
    drop_session("server silent");
    update_model();
  } else if (!profile_pending_.empty() && elapsed(t, profile_pending_at_) > kProfileReplyMs) {
    // The switch may still have happened: reconnect, and the welcome says which profile answers.
    hal_.transport->close();
    drop_session("no answer to the profile switch");
    update_model();
  }

  if (ota_busy() && elapsed(t, ota_last_rx_) > kOtaIdleMs) {
    ota_fail("timeout", "the update stalled");
    update_model();
  }
  if (ota_ == Ota::Restarting && static_cast<int32_t>(t - ota_restart_at_) >= 0) {
    ota_ = Ota::Idle;  // hardware never returns from restart()
    hal_.updater->restart();
    update_model();
  }

  // Whatever ended the turn some other way (a timeout, a new screen) ends the recording too.
  if (rec_on_ && mode_ != Mode::Listening && mode_ != Mode::Thinking) discard_recording();
  if (rec_on_) {
    if (rec_live_) {
      pump_recording();  // what the link refused before
    } else if (can_talk()) {
      resend_recording();
      update_model();
    } else if (phase_ == Phase::Online && !paired_) {
      // No longer paired: Hermes won't take it.
      log(LogLevel::Warn, "dropped a held recording: the device isn't paired");
      ++rec_stats_.dropped;
      if (mode_ == Mode::Listening && hal_.mic) hal_.mic->stop();
      discard_recording();
      mode_ = Mode::Idle;
      update_model();
    }
    if (recording_held() && rec_done_ && static_cast<int32_t>(t - rec_wait_until_) >= 0) {
      log(LogLevel::Warn, "dropped a held recording: no connection within " +
                              std::to_string(kRecordingWaitMs / 1000) + " s");
      ++rec_stats_.dropped;
      discard_recording();
      mode_ = Mode::Idle;
      mode_since_ = t;
      notice_ = tr(i18n::Msg::CouldntSendRecording);
      notice_until_ = t + 8000;
      update_model();
    }
  }
  if (mode_ == Mode::Listening && elapsed(t, mode_since_) > kMaxUtteranceMs) {
    if (hands_free_) finish_listening();
    else end_held_recording();
    update_model();
  }
  if (!prompt_id_.empty() || !choice_id_.empty()) last_turn_rx_ = t;  // Hermes is waiting for the user, not stuck
  // Hermes ends every turn it starts (turn.end), and a lost connection ends it here: once
  // it has started, the device waits on (the screen lit) through a long task.
  if (mode_ == Mode::Thinking && elapsed(t, last_turn_rx_) > (turn_started_ ? kTurnTimeoutMs : kThinkingTimeoutMs)) {
    if (rec_on_) cancel_upload("timeout");  // a recording the link never finished taking
    mode_ = Mode::Idle;
    notice_ = tr(i18n::Msg::NoReplyFromHermes);
    notice_until_ = t + 8000;
    update_model();
  }
  if (mode_ == Mode::Responding && !speaking()) {
    bool settled = turn_done_ || (reply_final_ && elapsed(t, last_turn_rx_) > kSettleAfterReplyMs);
    if (settled) {
      mode_ = Mode::Idle;
      mode_since_ = t;
      reply_until_ = t + kReplyLingerMs;
      update_model();
    }
  }
  if (overlay_ != Overlay::None && overlay_until_ && static_cast<int32_t>(t - overlay_until_) >= 0) {
    dismiss_overlay();
    update_model();
  }
  if (!prompt_id_.empty() && prompt_until_ && static_cast<int32_t>(t - prompt_until_) >= 0) {
    clear_prompt();
    update_model();
  }
  if (!choice_id_.empty() && choice_until_ && static_cast<int32_t>(t - choice_until_) >= 0) {
    clear_choice();  // silent, like a question: the server stops waiting on its own
    update_model();
  }
  if (notice_until_ && static_cast<int32_t>(t - notice_until_) >= 0) {
    notice_.clear();
    notice_until_ = 0;
    update_model();
  }
  if (profile_.cancel_hold && cancel_held_ && !talk_held_ && !settings_open() && !cancel_long_fired_ &&
      !prompt_showing() && !camera_open_) {
    uint32_t held = t - cancel_down_at_;
    if (held >= kNewSessionHoldMs) {
      cancel_long_fired_ = true;
      start_new_session();
      update_model();
    } else if (held >= kNewSessionHintMs && can_talk()) {
      uint32_t left = (kNewSessionHoldMs - held + 999) / 1000;
      std::string hint = tr(interpret_ ? i18n::Msg::InterpreterOffIn : i18n::Msg::NewSessionIn, {std::to_string(left)});
      if (hint != hint_flash_) {
        set_hint_flash(std::move(hint));
        hint_countdown_ = true;
        update_model();
      }
    }
  }
  if (hint_flash_until_ && static_cast<int32_t>(t - hint_flash_until_) >= 0) {
    hint_flash_.clear();
    hint_flash_until_ = 0;
    update_model();
  }

  // Text that follows a hero screen, such as a reply after its speech, gets its first page's reading time.
  if (model_.hero) page_at_ = t + page_dwell_ms();
  if (static_cast<int32_t>(t - page_at_) >= 0) {
    page_at_ = t + page_dwell_ms();
    if (turn_page()) update_model();
  }

  flush_sensors();
  flush_display_state();
  timer_tick();
  perf_tick();

  if (t - frame_at_ >= kFrameMs) {
    frame_at_ = t;
    // The port's time of day feeds the clock face; read once per frame.
    wall_valid_ = hal_.system && hal_.system->wall_time(wall_);
    ++model_.frame;
    update_model();
  }
}

void App::update_model() {
  UiModel& m = model_;
  // Whether the choice was in front until now; the screens that return early below leave it behind.
  const bool choice_was_front = choice_front_;
  choice_front_ = false;
  // A recording held through a lost connection keeps its screen over the connecting ones.
  const bool held = recording_held() && (mode_ == Mode::Listening || mode_ == Mode::Thinking);
  if (mode_ != Mode::Responding) reply_shown_ = false;
  m.title = name_;
  m.lang = lang_;
  m.code.clear();
  m.clock_time.clear();
  m.clock_date.clear();
  m.detail.clear();
  m.body.clear();
  m.body_scale = 0;
  m.yes.clear();
  m.no.clear();
  m.qr = nullptr;
  m.face = face_ ? &*face_ : nullptr;
  m.expression = expression_now();
  m.expression_still = expression_still();
  m.dash.clear();
  m.items.clear();
  m.card_progress = -1;
  m.card_qr = nullptr;
  m.item_sel = -1;
  m.widget_rest = false;
  m.shift_step = -1;  // the clock's own minute; a round of resting widgets sets its own below
  m.hero = false;
  m.name_target = false;
  m.caption_lines = 1;
  m.scroll = scroll_;
  m.level = level_;
  level_drawn_ = true;
  m.speaking = speaking();
  m.color_test = false;
  m.settings_hold = settings_hold_live();
  m.timer_permille = timer_permille();
  m.animate = animation_;
  m.progress_permille = -1;
  m.flash = false;
  m.battery = m.face_battery = -1;
  m.battery_charging = m.battery_low = false;
  m.battery_icon = battery_display_ != BatteryIndicator::Percentage;
  m.battery_text = battery_display_ != BatteryIndicator::Icon;
  if (battery_display_ != BatteryIndicator::Off) {
    if (const auto percent = display_battery_percent()) {
      const auto& p = *power_status_;
      m.battery = static_cast<int8_t>(std::min<int>(*percent, 100));
      m.battery_charging = p.charging == true;
      m.battery_low = *percent <= low_battery_level() && p.external_power == false;
      // A voltage estimate reads high on a charger, so show the icon without a number there,
      // with the bolt even once the cell is full and the charger has stopped.
      if (battery_is_estimated() && (p.charging == true || p.external_power == true)) {
        m.battery_icon = true;
        m.battery_text = false;
        m.battery_charging = true;
      }
    }
  }

  switch (phase_) {
    case Phase::NoNetwork:
    case Phase::Boot: m.link = Link::Offline; break;
    case Phase::Connecting:
    case Phase::Handshake: m.link = network_up_ ? Link::Connecting : Link::Offline; break;
    case Phase::Online: m.link = Link::Online; break;
  }
  if (m.link == Link::Offline && network_up_) m.link = Link::Network;
  using i18n::Msg;
  const std::string talk = control(profile_.talk_label);
  const std::string cancel = control(profile_.cancel_label);
  if (!wifi_setup_text_.empty()) {
    m.screen = Screen::Setup;
    m.headline = tr(Msg::WifiSetup);
    m.detail = tr(Msg::ConnectYourPhone);
    m.body = wifi_setup_text_;
    m.qr = wifi_setup_qr_.ok() ? &wifi_setup_qr_ : nullptr;
    m.scroll = 0;
    m.hint = profile_.touch_screen ? std::string(tr(Msg::SwipeDownToClose)) : tr(Msg::ButtonToClose, {cancel});
    render(m);
    return;
  }
  if (phone_pairing_) {
    m.screen = Screen::Setup;
    m.scroll = 0;
    if (phone_passkey_.empty()) {
      m.headline = tr(Msg::PairAPhone);
      m.detail = tr(Msg::BluetoothName, {name_});
      m.body = tr(Msg::PhonePairIntro, {name_});
    } else {
      m.headline = tr(Msg::PhoneCode, {phone_passkey_});
      m.detail = tr(Msg::TypeCodeOnPhone);
      m.body = tr(Msg::OnlyPhoneInFront);
    }
    m.hint = profile_.touch_screen ? std::string(tr(Msg::SwipeDownToCancel)) : tr(Msg::ButtonToCancel, {cancel});
    render(m);
    return;
  }
  if (settings_open()) {
    settings_model();
    if (!display_sleeping_) render(m);
    return;
  }

  if (phase_ == Phase::Boot) {
    m.screen = Screen::Boot;
    m.hero = true;
    m.headline = "Hermes";
    m.detail = tr(Msg::StartingFirmware, {profile_.firmware});
    m.hint = device_id_;
  } else if (ota_ == Ota::Receiving || ota_ == Ota::Restarting) {
    m.screen = Screen::Updating;
    m.hero = true;
    m.caption_lines = 2;
    const std::string version =
        ota_version_.empty() ? std::string(tr(Msg::NewFirmware)) : tr(Msg::FirmwareVersion, {ota_version_});
    if (ota_ == Ota::Restarting) {
      m.headline = tr(Msg::Restarting);
      m.detail = tr(Msg::Installed, {version});
      m.progress_permille = 1000;
    } else {
      m.headline = tr(Msg::Updating);
      const unsigned permille =
          ota_size_ ? static_cast<unsigned>(static_cast<uint64_t>(ota_received_) * 1000 / ota_size_) : 0;
      m.progress_permille = static_cast<int16_t>(permille);
      m.detail = tr(Msg::UpdateProgress,
                    {version, std::to_string(permille / 10), std::to_string((ota_size_ + 1023) / 1024)});
    }
    m.hint = tr(Msg::KeepPowerOn);
  } else if (alarm_) {
    m.screen = Screen::Alarm;
    m.headline = tr(Msg::TimerDone);
    m.detail = timer_label_;
    m.hint = profile_.touch_screen ? std::string(tr(Msg::TapScreenToStop)) : tr(Msg::ButtonToStop, {talk});
    m.flash = alarm_flash();
    // Its own return, as the settings branch has: the tail below must not overwrite the label or hint.
    if (!display_sleeping_) render(m);
    return;
  } else if (battery_alert_) {
    // The whole panel over whatever screen was up, for a few seconds; any input closes it and goes on.
    m.screen = Screen::LowBattery;
    m.headline = std::to_string(battery_alert_percent_) + "%";
    m.detail = std::string(tr(Msg::LowBatteryTitle)) + "\n" + tr(Msg::ConnectUsbToCharge);
    m.face_battery = static_cast<int8_t>(battery_alert_percent_);
    m.hint.clear();
    if (!display_sleeping_) render(m);
    return;
  } else if (power_notice_ == PowerNotice::Charged) {
    m.screen = Screen::Charged;
    m.headline = "100%";
    m.detail = std::string(tr(Msg::BatteryFull)) + "\n" + tr(Msg::YouCanUnplug);
    m.face_battery = 100;
    m.hint.clear();
    if (!display_sleeping_) render(m);
    return;
  } else if (power_notice_ == PowerNotice::Charging) {
    // The level as it reads now; a voltage estimate reads high on a charger, so it shows none.
    m.screen = Screen::Charging;
    const auto percent = display_battery_percent();
    const bool level = percent && !battery_is_estimated();
    m.headline = level ? std::to_string(*percent) + "%" : std::string();
    m.detail = tr(level ? Msg::Charging : Msg::UsbPower);
    m.face_battery = level ? static_cast<int8_t>(std::min<int>(*percent, 100)) : int8_t(-1);
    m.hint.clear();
    if (!display_sleeping_) render(m);
    return;
  } else if (camera_open_) {
    // The camera owns the rows between the bars: the draw step paints the live
    // view (and the countdown number over it) straight to them, and the photo
    // once. The Ui still draws the bars, and the alerts above cover the screen.
    camera_draw();
    camera_model();
    if (!display_sleeping_) render(m);
    return;
  } else if (!fatal_.empty()) {
    m.screen = Screen::Error;
    m.hero = true;
    m.caption_lines = kCaptionLines;
    m.headline = tr(Msg::SetupNeeded);
    // The status report keeps the English reason; the screen shows it translated.
    const std::string reason = fatal_ == i18n::english(Msg::NoServerConfigured) ? tr(Msg::NoServerConfigured) : fatal_;
    m.detail = reason + "\n" + (server_url_.empty() ? std::string(tr(Msg::SerialSetServer)) : tr(Msg::ServerUrl, {server_url_}));
    m.hint = tr(Msg::SeeDocs);
  } else if (phase_ == Phase::NoNetwork && !held) {
    m.screen = Screen::Offline;
    m.hero = true;
    m.caption_lines = 2;
    m.headline = tr(Msg::NoNetwork);
    m.detail = network_detail_.empty() ? std::string(tr(Msg::WaitingForWifi)) : network_detail_;
    m.hint = tr(Msg::ConfigureWifiSerial);
  } else if ((phase_ == Phase::Connecting || phase_ == Phase::Handshake) && !held) {
    m.screen = Screen::Connecting;
    m.hero = true;
    m.caption_lines = kCaptionLines;
    m.headline = tr(phase_ == Phase::Handshake ? Msg::Authenticating : Msg::ConnectingToHermes);
    m.detail = server_url_;
    if (!last_close_.empty() && attempts_ > 1) m.detail += "\n" + tr(Msg::ConnectError, {last_close_});
    if (reconnect_pending_ && waiting_for_tunnel()) {
      // The port's words, like the Wi-Fi detail: "Joining tailnet", or why it failed.
      m.detail = server_url_ + "\n" + (tunnel_detail_.empty() ? std::string("Joining tailnet") : tunnel_detail_);
    } else if (reconnect_pending_) {
      uint32_t wait = static_cast<int32_t>(reconnect_at_ - now()) > 0 ? (reconnect_at_ - now() + 999) / 1000 : 0;
      m.hint = tr(Msg::RetryIn, {std::to_string(wait)});
    } else {
      m.hint = tr(Msg::Attempt, {std::to_string(attempts_)});
    }
    if (wifi_wait_showing()) {
      // On Wi-Fi, but not through to Hermes: say which network, and what happens next.
      m.headline = tr(Msg::CantReachHermes);
      m.detail = tr(Msg::WifiNamed, {i18n::fold_to_font(wifi_wait_ssid_)}) + "\n" +
                 (wifi_wait_s_ ? tr(Msg::WifiNextIn, {std::to_string(wifi_wait_s_)}) : std::string(tr(Msg::WifiNoOther)));
      if (!last_close_.empty()) m.detail += "\n" + tr(Msg::ConnectError, {last_close_});
      if (on_wifi_next)
        m.hint = profile_.touch_screen && touch_talk_ ? std::string(tr(Msg::WifiNextTouch)) : tr(Msg::WifiNextButton, {talk});
    }
  } else if (!paired_ && !held) {
    m.screen = Screen::Pairing;
    m.hero = true;
    m.caption_lines = kCaptionLines;
    m.hint = tr(Msg::WaitingForApproval);
    if (!pairing_code_.empty()) {
      m.code = pairing_code_;
      m.headline = tr(Msg::PairingCode, {pairing_code_});
      m.detail = tr(Msg::RunOnHost, {pairing_command_});
    } else if (unpaired_reason_ == "routed") {  // no code can let it in; removing the route can
      m.headline = tr(Msg::RefusedByRoute);
      m.detail = tr(Msg::RemoveRouteOnHost);
      m.hint = device_id_;  // what the route's user_id matches
    } else {
      m.headline = tr(Msg::PairThisDevice);
      m.detail = tr(Msg::AskingForCode);
    }
  } else if (mode_ == Mode::Listening) {
    m.screen = Screen::Listening;
    m.hero = true;
    m.headline = tr(Msg::Listening);
    m.detail = hands_free_              ? std::string(tr(Msg::SpeakNowPause))
               : profile_.touch_screen && touch_talk_ ? std::string(tr(Msg::LiftFingerToSend))
                                       : tr(Msg::ReleaseToSend, {talk});
    // The connection was lost: recording goes on, and all of it is sent once it is back.
    if (held) m.detail = tr(Msg::OfflineStillRecording);
    m.hint = tr(Msg::ButtonToDiscard, {cancel});
    // The part of the recording limit used so far (the edge ring).
    m.progress_permille = static_cast<int16_t>(
        std::min<uint64_t>(1000, static_cast<uint64_t>(now() - mode_since_) * 1000 / kMaxUtteranceMs));
  } else if (!prompt_id_.empty()) {
    m.screen = Screen::Prompt;
    m.hero = true;
    m.caption_lines = kPromptLines;
    m.headline = prompt_title_.empty() ? std::string(tr(Msg::HermesAsks)) : prompt_title_;
    m.detail = prompt_text_;
    m.yes = profile_.touch_screen ? std::string(tr(Msg::TapYes)) : tr(Msg::ButtonYes, {talk});
    if (profile_.has_cancel_button)
      m.no = profile_.touch_screen ? std::string(tr(Msg::SwipeNo)) : tr(Msg::ButtonNo, {cancel});
    m.hint = tr(Msg::HermesWaiting);
  } else if (!choice_id_.empty()) {
    m.screen = Screen::Choice;
    // A question the header cannot hold whole wraps above the answers instead.
    const bool wraps = ui_ && ui_->choice_question_lines() > 0 &&
                       static_cast<int>(font::length(choice_title_)) > ui_->header_cols();
    m.headline = choice_title_.empty() || wraps ? std::string(tr(Msg::HermesAsks)) : choice_title_;
    if (wraps) m.detail = choice_title_;
    m.items = choice_options_;
    if (choice_steps()) m.items.push_back(tr(Msg::ChoiceCancel));
    m.item_sel = choice_keys() ? static_cast<int16_t>(choice_sel_) : int16_t(-1);
    m.scroll = choice_first_;
    m.hint = choice_steps()  ? tr(Msg::ChoiceStepHint, {cancel, talk})
             : choice_keys() ? tr(Msg::ChoicePickHint, {talk})
                             : std::string(tr(Msg::ChoiceTapHint));
  } else if (overlay_ == Overlay::Image) {
    m.screen = Screen::Image;
    m.headline = tr(Msg::Image);
    m.hint = tr(Msg::ButtonToClose, {cancel});
  } else if (overlay_ == Overlay::Profiles) {
    m.screen = Screen::Profiles;
    m.headline = tr(Msg::ProfileListTitle);
    m.face_row = m.mascot_row = -1;  // model_ is edited in place: an earlier profile's face must not linger
    // One cell per profile: its name, and its id, which picks the colour of its initial.
    for (size_t i = 0; i < agent_profiles_.size(); ++i) {
      const AgentProfile& p = agent_profiles_[i];
      const bool current = p.id == agent_profile_;
      m.dash.push_back({p.name, p.id, current ? DashRow::Tone::Waiting : DashRow::Tone::Dim});
      // The icon: the face the device holds for the current profile, the mascot for the default
      // one (which wears it when it has no face of its own); an initial for the rest.
      if (current && face_) m.face_row = static_cast<int16_t>(i);
      else if (p.id == "default" && (!current || !face_)) m.mascot_row = static_cast<int16_t>(i);
    }
    // The last cell opens Settings: it pages like a profile, and is never the current one.
    m.settings_row = static_cast<int16_t>(m.dash.size());
    m.dash.push_back({tr(Msg::Settings), std::string(), DashRow::Tone::Dim});
    m.hint = tr(Msg::ProfileListHint);
    if (grid_keys()) {  // a highlighted cell that TALK picks, as in a choice
      m.item_sel = static_cast<int16_t>(profile_sel_);
      m.hint = profile_.has_cancel_button ? tr(Msg::ProfileListHintButtons, {talk, cancel}) : tr(Msg::ChoicePickHint, {talk});
    }
    if (thumb_px_) {  // the profiles' own faces, where Hermes sent them
      m.thumb_px = static_cast<uint16_t>(thumb_px_);
      m.thumbs_rev = thumbs_rev_;
      m.thumbs.assign(agent_profiles_.size(), nullptr);
      for (size_t i = 0; i < agent_profiles_.size(); ++i) {
        const size_t slot = thumb_slot(agent_profiles_[i].id);
        if (slot < thumb_slots_.size() && thumb_slots_[slot].ready)
          m.thumbs[i] = thumbs_.get() + slot * static_cast<size_t>(thumb_px_) * thumb_px_;
      }
    }
    m.grid = profile_grid_;
    // With keys the page is the one that holds the highlight, also when Profiles per page changed
    // under the open grid.
    if (grid_keys() && ui_)
      if (const int per = ui_->profile_per_page(m); per > 0) profile_page_ = profile_sel_ / per * per;
    m.scroll = profile_page_;
  } else if (overlay_ == Overlay::Widgets && !widgets_.empty()) {
    // The whole panel is the widget's. Left open, the resting state takes turns: each minute
    // the clock or the next widget, dimmed and shifted like the clock face.
    // The turn changes every minute and the burn-in shift once per round of turns, so each
    // face meets all nine offsets whatever the number of widgets.
    const int n = static_cast<int>(widgets_.size());
    const int minutes = wall_.hour * 60 + wall_.minute;
    const int turn = clock_showing_ ? minutes % (n + 1) : 0;
    m.screen = Screen::Widget;
    m.widget_rest = clock_showing_;
    m.widget_count = static_cast<uint8_t>(n);
    m.widget_index = static_cast<uint8_t>(clock_showing_ ? std::max(0, turn - 1) : std::min(widget_index_, n - 1));
    m.widget = widgets_[m.widget_index];
    m.clock_minute = wall_.minute;
    if (clock_showing_ && turn == 0) clock_model(m);
    if (clock_showing_) m.shift_step = static_cast<int16_t>(minutes / (n + 1));
  } else if (overlay_ == Overlay::Dashboard) {
    m.screen = Screen::Dashboard;
    m.headline = dash_headline_;
    m.dash = dash_rows_;
    m.scroll = dash_scroll_;
    m.hint = profile_.touch_screen ? std::string(tr(Msg::SwipeDownToClose)) : tr(Msg::ButtonToClose, {cancel});
  } else if (overlay_ == Overlay::Card) {
    m.screen = Screen::Card;
    m.headline = card_title_.empty() ? "Hermes" : card_title_;
    m.hint = tr(Msg::ButtonToClose, {cancel});
    // A short card is a caption under the mascot; a long one gets the text layout and pages, as
    // does a structured one (a list, a progress bar or a code).
    m.hero = !card_rich() &&
             (!ui_ || static_cast<int>(wrap_text(card_body_, ui_->layout().hero_cols).size()) <= kCaptionLines);
    if (m.hero) {
      m.caption_lines = kCaptionLines;
      m.detail = card_body_;
    } else {
      m.body = card_body_;
      m.scroll = card_scroll_;
      m.items = card_items_;
      m.card_progress = card_progress_;
      m.card_qr = card_qr_.ok() ? &card_qr_ : nullptr;
    }
  } else if (mode_ == Mode::Thinking) {
    m.screen = Screen::Thinking;
    m.hero = true;
    m.headline = tr(Msg::Thinking);
    // The live status phrase when Hermes sends one, else what speech-to-text heard.
    m.detail = held ? std::string(tr(Msg::ReconnectingToSend)) : status_;
    if (!user_echo_.empty()) {
      m.body = "\"" + user_echo_ + "\"";
      if (m.detail.empty()) m.detail = m.body;
    }
    m.hint = tr(Msg::ButtonToStop, {cancel});
  } else if (mode_ == Mode::Responding) {
    m.screen = Screen::Responding;
    // In interpreter mode the label stays while the translation is spoken: it names who speaks
    // next, and that person may answer before the speech has ended.
    m.headline = interpret_ ? interpret_label_.c_str() : m.speaking ? tr(Msg::Speaking) : "Hermes";
    m.detail = status_;
    m.body = reply_;
    m.hint = profile_.touch_screen && touch_talk_ ? std::string(tr(Msg::HoldToReply)) : tr(Msg::ButtonToReply, {talk});
    // Spoken audio can start before the text arrives: let the mascot talk meanwhile.
    m.hero = reply_.empty();
    // While it is spoken, the face talks over the reply's latest two lines, where they fit.
    if (interpret_) {
      interpret_text(m);  // the translation is for the other person to read: never the caption
    } else if (m.speaking && !reply_shown_ && ui_ && ui_->talk_caption_fits()) {
      m.hero = true;
      m.caption_lines = 2;
      const std::string& text = reply_.empty() ? status_ : reply_;
      const int cols = ui_->layout().hero_cols;
      if (text != caption_text_ || cols != caption_cols_) {
        caption_text_ = text;
        caption_cols_ = cols;
        caption_ = latest_lines(text, cols);
      }
      m.detail = caption_;
    }
  } else {
    m.screen = Screen::Ready;
    m.headline = tr(Msg::Ready);
    m.body = reply_;
    const bool tap = talk_mode_ == TalkMode::Tap;
    m.hint = profile_.touch_screen && touch_talk_ ? std::string(tr(tap ? Msg::TapScreenToTalk : Msg::HoldScreenToTalk))
                                   : tr(tap ? Msg::TapButtonToTalk : Msg::HoldButtonToTalk, {talk});
    bool showing_reply = !reply_.empty() && static_cast<int32_t>(reply_until_ - now()) > 0;
    m.hero = !showing_reply;
    if (m.hero) {
      const bool switching = agent_profiles_.size() > 1;
      // Another profile by its name; the default one by its own name, when Hermes gives it one.
      if (switching && agent_profile_ != "default")
        m.headline = tr(Msg::ProfileGreeting, {agent_profile_name()});
      else if (!agent_name_.empty())
        m.headline = tr(Msg::ProfileGreeting, {agent_name_});
      else
        m.headline = std::string(tr(Msg::HiImHermes));
      m.detail = tr(reply_.empty() || !profile_.has_scroll_buttons ? Msg::AskMeAnything : Msg::UpShowsLastReply);
      const bool sessions = dashboard_ready_ && can_open_dashboard() && reply_.empty();
      if (sessions)
        m.detail = profile_.touch_screen ? std::string(tr(Msg::SwipeDownForSessions)) : tr(Msg::ButtonShowsSessions, {cancel});
      // A running timer's time left is the caption's line (after the profile hint, when there is one).
      const bool timing = timer_running_;
      if (timing) m.detail = tr(Msg::TimerLeft, {timer_left_text()});
      if (switching) {
        // In tap-to-talk mode a tap records, so the name is no target there, unless the touchscreen doesn't talk.
        m.name_target = profile_.touch_screen && (talk_mode_ == TalkMode::Hold || !touch_talk_);
        m.detail = tr(profile_.touch_screen ? Msg::ProfileSwipe : Msg::ProfileInSettings) +
                   ((sessions || timing) ? "\n" + m.detail : "");
        m.caption_lines = 2;
      }
      if (interpret_) {  // who speaks next and into what, in place of the greeting
        m.headline = interpret_label_;
        m.detail = tr(Msg::Interpreter);
        m.name_target = false;
        m.caption_lines = 1;
      }
    } else if (interpret_) {
      m.headline = interpret_label_;
      interpret_text(m);
    }
    if (clock_showing_) clock_model(m);
  }
  bool keeps_detail = m.screen == Screen::Pairing || m.screen == Screen::Boot || m.screen == Screen::Prompt ||
                      m.screen == Screen::Choice ||
                      m.screen == Screen::Profiles;
  if (!notice_.empty() && !keeps_detail) m.detail = notice_;
  if (m.screen == Screen::Ready && m.hero && power_status_ && power_status_->battery_percent &&
      *power_status_->battery_percent <= 10 && power_status_->external_power == false)
    m.detail = tr(Msg::LowBattery);
  if (!hint_flash_.empty()) m.hint = hint_flash_;
  // The press guard counts from when the choice comes to the front (choice_armed).
  choice_front_ = m.screen == Screen::Choice;
  if (choice_front_ && !choice_was_front) choice_since_ = now();
  if (!display_sleeping_) render(m);
}

// The resting clock owns the whole panel: the time, the date and the mascot.
void App::clock_model(UiModel& m) const {
  using i18n::Msg;
  m.screen = Screen::Clock;
  m.clock_time = clock_time_text(wall_, clock_24h_);
  m.clock_date = tr(Msg::ClockDate,
                    {tr(static_cast<Msg>(static_cast<int>(Msg::WeekdaySun) + std::min<unsigned>(wall_.weekday, 6))),
                     tr(static_cast<Msg>(static_cast<int>(Msg::MonthJan) + std::clamp<int>(wall_.month, 1, 12) - 1)),
                     std::to_string(wall_.day)});
  m.clock_minute = wall_.minute;
  m.clock_second = wall_.second;
  m.hero = false;
  m.name_target = false;
  m.hint.clear();
  m.detail.clear();
  m.body.clear();
}

// --------------------------------------------------------------------------
// Console

std::string App::status_json() const { return status_value().dump(); }

json::Value App::status_value() const {
  json::Value s = json::Value::object();
  const char* phase = "boot";
  switch (phase_) {
    case Phase::Boot: phase = "boot"; break;
    case Phase::NoNetwork: phase = "no_network"; break;
    case Phase::Connecting: phase = "connecting"; break;
    case Phase::Handshake: phase = "handshake"; break;
    case Phase::Online: phase = "online"; break;
  }
  s.set("device_id", device_id_)
      .set("name", name_)
      .set("board", profile_.board)
      .set("firmware", profile_.firmware)
      .set("phase", phase)
      .set("screen", screen_name(model_.screen))
      .set("paired", paired_)
      .set("profile", agent_profile_)
      .set("server", server_url_)
      .set("network", network_up_);
  if (profile_.tailnet) {
    json::Value tn = json::Value::object();
    tn.set("on", tailnet_on_).set("key", !tailnet_key_.empty()).set("up", tunnel_up_);
    if (!tunnel_detail_.empty()) tn.set("detail", tunnel_detail_);
    s.set("tailnet", tn);
  }
  s.set("display_sleeping", display_sleeping_);
  if (can_sleep_face_down()) s.set("face_down", face_down_);
  // The language the screen is in, and whether it follows Hermes's (`language` auto).
  s.set("language", i18n::info(lang_).code).set("language_auto", lang_auto_);
  if (hal_.power) s.set("power", power_value());
  if (!pairing_code_.empty()) s.set("pairing_code", pairing_code_);
  if (!unpaired_reason_.empty()) s.set("unpaired_reason", unpaired_reason_);
  if (!prompt_id_.empty()) s.set("prompt", prompt_id_);
  if (!choice_id_.empty()) s.set("choice", choice_id_);
  if (interpret_) s.set("interpret", interpret_label_);
  if (timer_active()) s.set("timer", timer_value());
  if (expression_ != mascot::Expression::Neutral) s.set("expression", mascot::expression_name(expression_));
  if (on_phone_pair) s.set("phone", phone_value());
  if (relay_status) s.set("relay", relay_status());
  if (!fatal_.empty()) s.set("error", fatal_);
  if (ota_ != Ota::Idle) {
    json::Value u = json::Value::object();
    u.set("state", ota_ == Ota::Offered ? "offered" : ota_ == Ota::Receiving ? "receiving" : "restarting")
        .set("version", ota_version_)
        .set("received", ota_received_)
        .set("size", ota_size_);
    s.set("update", u);
  }
  return s;
}

json::Value App::diag_value() {
  json::Value r = json::Value::object();
  r.set("device_id", device_id_).set("board", profile_.board).set("firmware", profile_.firmware);
  json::Value conn = json::Value::object();
  conn.set("attempts", attempts_).set("network", network_detail_);
  if (tailnet_wanted()) conn.set("tailnet", tunnel_up_ ? std::string("up") : tunnel_detail_.empty() ? std::string("joining") : tunnel_detail_);
  if (!last_close_.empty()) conn.set("last_close", last_close_);
  if (online_since_) conn.set("online_s", (now() - online_since_) / 1000);
  conn.set("closes_total", closes_total_);
  json::Value closes = json::Value::array();
  for (const auto& c : closes_) {
    json::Value e = json::Value::object();
    e.set("ago_s", (now() - c.at) / 1000).set("reason", c.reason).set("during", c.during);
    closes.push(e);
  }
  conn.set("closes", closes);  // oldest first
  r.set("connection", conn);
  json::Value rec = json::Value::object();
  rec.set("buffer", rec_.ready() ? static_cast<int64_t>(rec_.capacity()) : int64_t(0))
      .set("held", rec_stats_.held)
      .set("resent", rec_stats_.resent)
      .set("dropped", rec_stats_.dropped);
  if (rec_stats_.any) {
    json::Value last = json::Value::object();
    last.set("ms", rec_stats_.last_ms).set("frames_lost", rec_stats_.last_unsent);
    if (rec_.ready()) last.set("backlog_peak_ms", rec_stats_.last_backlog_ms).set("resends", rec_stats_.last_resends);
    rec.set("last", last);
  }
  r.set("recordings", rec);
  r.set("app", status_value());
  if (frame_stats_) r.set("frames", frame_stats_->to_json());
  if (on_diag) on_diag(r);
  if (wifi_view && hal_.storage) {
    json::Value saved = json::Value::object();
    add_wifi_networks(saved);
    r.set("wifi_networks", saved);
  }
  return r;
}

std::string App::diag_report() { return "@diag " + diag_value().dump(); }

bool App::known_setting(std::string_view key) const {
  for (const char* k : kSettingKeys) {
    if (key == k) return true;
  }
  for (const auto& k : profile_.extra_settings) {
    if (key == k) return true;
  }
  if (profile_.tailnet) {
    for (const char* k : kTailnetKeys) {
      if (key == k) return true;
    }
  }
  return false;
}

std::string App::console(std::string_view raw, bool usb, uint32_t phone_generation) {
  cancel_revoked_recording();
  if (phone_generation && (!phone_authorized || !phone_authorized(phone_generation)))
    return "@error phone disconnected";
  std::string line = trim(raw);
  if (line.empty()) return {};
  size_t sp = line.find(' ');
  std::string cmd = line.substr(0, sp);
  std::string rest = sp == std::string::npos ? std::string() : trim(std::string_view(line).substr(sp + 1));

  if (phone_generation) {
    // A connection ticket identifies a phone, never the question it saw.
    // Keep explicit replies and indirect menu/button answers local. An
    // existing phone recording may still finish while a question waits.
    const bool question = !prompt_id_.empty() || !choice_id_.empty();
    const bool owns_capture = mode_ == Mode::Listening && phone_recording_ == phone_generation;
    // A queued cancel has no Hermes turn ID. It may stop this phone's
    // live capture, but must never become a generic cancel after handoff.
    if (cmd == "cancel" && !owns_capture) return "@error no active phone recording";
    const bool finishing_voice = owns_capture && (cmd == "release" || (cmd == "talk" && hands_free_));
    const bool read_only = cmd == "help" || cmd == "status" || cmd == "get" || cmd == "diag" ||
                           (cmd == "phone" && rest.empty()) ||
                           (cmd == "wifi" && (rest.empty() || rest == "list"));
    const bool forget = cmd == "phone" && rest == "forget";
    if (cmd == "yes" || cmd == "no" || cmd == "choose" ||
        (question && !finishing_voice && !read_only && !forget))
      return "@error answer on the watch or USB";
    // Check at dispatch: even the same connection can have queued a command
    // before the wearer started a new recording. Once released, a buffered
    // upload belongs to the watch until audio.end, regardless of its origin.
    if (recording_unsent() && !read_only && !finishing_voice &&
        !(owns_capture && (cmd == "cancel" || forget))) {
      if (mode_ == Mode::Listening && !owns_capture && (cmd == "talk" || cmd == "release"))
        return "@error recording started locally";
      return "@error recording in progress";
    }
    if (cmd == "forget-key" || cmd == "factory-reset") return "@error reset requires USB";
    if (cmd == "settings" || (cmd == "phone" && (rest == "pair" || rest == "pair close")))
      return "@error setup requires the watch or USB";
    if (cmd == "wifi" && !rest.empty() && rest != "list") return "@error Wi-Fi configuration requires USB";
    // A release alone selects the highlighted menu item, including the grid's Settings gear.
    if ((settings_open() || profile_picker_open() || wifi_setup_open() || phone_pairing_) &&
        (cmd == "talk" || cmd == "release" || cmd == "cancel" || cmd == "say" || cmd == "camera"))
      return "@error local controls in use";
  }

  if (cmd == "help") {
    std::string keys;
    for (const char* k : kSettingKeys) keys += std::string(" ") + k;
    for (const auto& k : profile_.extra_settings) keys += " " + k;
    if (profile_.tailnet)
      for (const char* k : kTailnetKeys) keys += std::string(" ") + k;
    return "@help commands: status | diag [log] | log <tag | *> <level> | get <key> | set <key> <value> | say <text> | talk | release | "
           "cancel | new-session | camera [close] | settings [close] | wifi-setup [close] | wifi [list | add <ssid> [password] | join <ssid> | "
           "jump <ssid> | move <ssid> <position> | forget <ssid>] | phone [pair [close] | forget] | perf [on | off | reset | budget <us> | bench [scroll | mascot | redraw | all]] | face [<expression> [seconds]] | yes | no | choose <n> | choose cancel | reconnect | forget-key | factory-reset [local]   keys:" + keys;
  }
  if (cmd == "status") return "@status " + status_json();
  if (cmd == "phone") {
    if (!on_phone_pair) return "@error Bluetooth is not enabled on this board";
    if (rest.empty()) return "@phone " + phone_value().dump();
    if (rest == "pair") return start_phone_pairing() ? "@ok phone pairing open" : "@error phone pairing unavailable";
    if (rest == "pair close") { close_phone_pairing(); return "@ok phone pairing closed"; }
    if (rest == "forget") {
      close_phone_pairing();
      const bool forgotten = on_phone_forget && on_phone_forget();
      cancel_revoked_recording();
      if (!forgotten)
        return "@error phone forget: bond removal unconfirmed; restart and retry over USB";
      usb_bond_erase_failed_ = false;
      on_phone_status(0, false);
      return "@ok phone forget";
    }
    return "@error usage: phone [pair [close] | forget]";
  }
  if (cmd == "wifi-setup") {
    // The setup portal can also replace the gateway address.
    if (phone_generation) return "@error Wi-Fi setup requires the watch or USB";
    if (rest == "close") {
      close_wifi_setup();
      if (wifi_setup_closing && wifi_setup_closing())
        return "@error setup network still closing; retrying, restart the device if it stays up";
      return "@ok Wi-Fi setup closed";
    }
    return start_wifi_setup() ? "@ok " + wifi_setup_text_ : "@error Wi-Fi setup unavailable";
  }
  if (cmd == "wifi") return wifi_command(rest);
  if (cmd == "settings") {
    if (rest == "close") { close_settings(); return "@ok settings closed"; }
    return open_settings() ? "@ok settings" : "@error settings unavailable during a prompt or update";
  }
  if (cmd == "camera") {
    if (rest == "close") { close_camera(); return "@ok camera closed"; }
    return open_camera() ? "@ok camera" : "@error camera unavailable (no camera, or during a prompt, update or pairing)";
  }
  if (cmd == "perf") return perf_command(rest);
  if (cmd == "face") return face_command(rest);
  if (cmd == "diag" && rest.empty()) return diag_report();
  if (cmd == "diag" && rest == "log") {
    if (!recent_log) return "@error this device keeps no log";
    std::string out = recent_log();
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out + "@log end";
  }
  if (cmd == "log") {
    if (!on_log_level) return "@error this device has no log levels";
    size_t ls = rest.find(' ');
    std::string tag = rest.substr(0, ls);
    std::string level = ls == std::string::npos ? std::string() : trim(std::string_view(rest).substr(ls + 1));
    bool known = false;
    for (const char* l : kLogLevels) known = known || level == l;
    if (tag.empty() || !known) return "@error usage: log <tag | *> <none | error | warn | info | debug>";
    if (!on_log_level(tag, level)) return "@error could not set the log level";
    return "@ok log " + tag + " " + level;
  }
  if (cmd == "get" || cmd == "set") {
    size_t ks = rest.find(' ');
    std::string key = rest.substr(0, ks);
    if (!known_setting(key)) return "@error unknown key";
    if (phone_generation && cmd == "set" &&
        (key == "server" || key == "token" || key == "tailnet" || key == "ts_key" || key == "link"))
      return "@error gateway configuration requires USB";
    if (phone_generation && cmd == "set" && (key == "wifi_ssid" || key == "wifi_pass" || key == "wifi_deep_sleep"))
      return "@error Wi-Fi configuration requires USB";
    if (cmd == "get") {
      std::string v = setting(key);
      json::Value out = json::Value::object();
      out.set("key", key).set("value", is_secret(key) && !v.empty() ? std::string("<set>") : v);
      return "@value " + out.dump();
    }
    std::string value = ks == std::string::npos ? std::string() : trim(std::string_view(rest).substr(ks + 1));
    if (key == "screen_timeout" && !value.empty() &&
        (value.size() > 4 || value.find_first_not_of("0123456789") != std::string::npos || std::atoi(value.c_str()) > 3600))
      return "@error screen_timeout must be 0..3600 seconds";
    if (key == "battery_display" && !value.empty() && value != "icon" && value != "percentage" && value != "both" &&
        value != "off")
      return "@error battery_display must be icon, percentage, both or off";
    if (key == "battery_estimate" && !value.empty() && value != "off" && value != "liion")
      return "@error battery_estimate must be off or liion";
    if (key == "face_down_sleep" && !value.empty() && value != "on" && value != "off")
      return "@error face_down_sleep must be on or off";
    if (key == "touch_wake" && !value.empty() && value != "on" && value != "off")
      return "@error touch_wake must be on or off";
    if (key == "battery_alert" && !value.empty() && value != "off" && !parse_battery_alert(value, nullptr))
      return "@error battery_alert must be off or up to 3 percentages from 1 to 50, like 10,5";
    if (key == "battery_alert_sound" && !value.empty() && value != "on" && value != "off")
      return "@error battery_alert_sound must be on or off";
    if (key == "charging_notice" && !value.empty() && value != "on" && value != "off")
      return "@error charging_notice must be on or off";
    if (key == "charging_sound" && !value.empty() && value != "on" && value != "off")
      return "@error charging_sound must be on or off";
    if (key == "charged_notice" && !value.empty() && value != "on" && value != "off")
      return "@error charged_notice must be on or off";
    if (key == "charged_sound" && !value.empty() && value != "on" && value != "off")
      return "@error charged_sound must be on or off";
    if (key == "double_home" && !value.empty() && value != "on" && value != "off")
      return "@error double_home must be on or off";
    if (key == "wake_talk" && !value.empty() && value != "on" && value != "off")
      return "@error wake_talk must be on or off";
    if (key == "touch_talk" && !value.empty() && value != "on" && value != "off")
      return "@error touch_talk must be on or off";
    if (key == "wifi_deep_sleep" && !value.empty() && value != "on" && value != "off")
      return "@error wifi_deep_sleep must be on or off";
    if (key == "animation" && !value.empty() && value != "on" && value != "off")
      return "@error animation must be on or off";
    if (key == "sd_log" && !value.empty() && value != "on" && value != "off")
      return "@error sd_log must be on or off";
    if (key == "profile_grid" && !value.empty() && value != "4" && value != "6" && value != "9" && value != "16")
      return "@error profile_grid must be 4, 6, 9 or 16";
    if (key == "link" && !value.empty() && value != "auto" && value != "wifi" && value != "phone")
      return "@error link must be auto, wifi or phone";
    if (key == "clock" && !value.empty() &&
        (value.size() > 4 || value.find_first_not_of("0123456789") != std::string::npos ||
         (std::atoi(value.c_str()) != 0 && (std::atoi(value.c_str()) < 5 || std::atoi(value.c_str()) > 3600))))
      return "@error clock must be 0 (off) or 5..3600 seconds";
    if (key == "time_format" && !value.empty() && value != "12h" && value != "24h")
      return "@error time_format must be 12h or 24h";
    if (key == "tailnet" && !value.empty() && value != "on" && value != "off")
      return "@error tailnet must be on or off";
    if (key == "ts_key" && !value.empty() && !valid_tailnet_key(value))
      return "@error ts_key must be a Tailscale auth key (tskey-...)";
    if (key == "language" && !value.empty() && value != "auto" && !i18n::parse(value))
      return "@error language must be one of:" + language_codes();
    if (!hal_.storage) return "@error no storage";
    if ((key == "wifi_ssid" || key == "wifi_pass" || key == "server" || key == "ts_key" || key == "tailnet") &&
        !WifiNetworks::recover(*hal_.storage)) return "@error Wi-Fi settings recovery pending";
    if (value.empty()) {
      if (!hal_.storage->erase_checked(setting_storage_key(key))) return "@error could not clear " + key;
    } else if (!hal_.storage->set(setting_storage_key(key), value)) return "@error could not save " + key;
    load_settings();
    if (key == "wifi_ssid" || key == "wifi_pass") {
      // These keys hold the first saved network: bring the list in line.
      WifiNetworks networks = WifiNetworks::load(*hal_.storage);
      if (networks.dirty()) networks.save(*hal_.storage);
    }
    if (key == "server" || key == "token") {
      // Reconnect with the new endpoint or credentials.
      fatal_.clear();
      if (phase_ != Phase::Boot && phase_ != Phase::NoNetwork) {
        hal_.transport->close_for_reconnect();
        drop_session("reconfigured");
      }
      backoff_ = 0;
      reconnect_pending_ = network_up_;
      reconnect_at_ = now();
    }
    if (key == "tailnet" || key == "ts_key") tailnet_reconfigured();
    if (on_setting_changed) on_setting_changed(key);
    update_model();
    return "@ok " + key;
  }
  if (cmd == "say") {
    if (recording_unsent()) return "@error recording in progress";
    submit_text(rest);
    return "@ok say";
  }
  if (phone_generation && (cmd == "talk" || cmd == "release" || cmd == "cancel") &&
      (talk_held_ || cancel_held_ || settings_chord_fired_))
    return "@error local controls in use";
  if (cmd == "talk") {
    const bool listening = mode_ == Mode::Listening;
    // Never arm a physical double press or leave half of the TALK+CANCEL setup chord held.
    on_button(Button::Talk, true, phone_generation != 0);
    if (phone_generation) talk_held_ = false;
    if (!listening && mode_ == Mode::Listening) phone_recording_ = phone_generation;
    return "@ok talk";
  }
  if (cmd == "release") {
    on_button(Button::Talk, false);
    return "@ok release";
  }
  if (cmd == "cancel") {
    on_button(Button::Cancel, true);
    on_button(Button::Cancel, false);
    return "@ok cancel";
  }
  if (cmd == "yes" || cmd == "no") {
    if (prompt_id_.empty()) return "@error no question to answer";
    answer_prompt(cmd == "yes");
    update_model();
    return "@ok " + cmd;
  }
  if (cmd == "choose") {  // choose <n> picks the nth answer, counting from 1; choose cancel cancels
    if (choice_id_.empty()) return "@error no choice to answer";
    const int n = std::atoi(rest.c_str());
    if (rest != "cancel" && (n < 1 || n > static_cast<int>(choice_options_.size()))) return "@error no such answer";
    answer_choice(rest == "cancel" ? -1 : n - 1);
    update_model();
    return "@ok choose";
  }
  if (cmd == "new-session") {
    start_new_session();
    update_model();
    return can_talk() ? "@ok new-session" : "@error not connected";
  }
  if (cmd == "reconnect") {
    if (phase_ != Phase::Boot && phase_ != Phase::NoNetwork) {
      hal_.transport->close_for_reconnect();
      drop_session("manual reconnect");
    }
    backoff_ = 0;
    reconnect_pending_ = network_up_;
    reconnect_at_ = now();
    update_model();
    return "@ok reconnect";
  }
  if (cmd == "forget-key" || cmd == "factory-reset") {
    const bool local = line == "factory-reset local";
    if (cmd == "factory-reset" && !rest.empty() && !local) return "@error usage: factory-reset [local]";
    if (cmd == "factory-reset" && on_phone_forget && hal_.updater && hal_.updater->pending_verify())
      return "@error factory-reset: confirm the firmware update before resetting";
    // The host can fail after startup. Require a failed USB reset on this boot,
    // which also revokes phone access before local credentials can be erased.
    if (local && (!usb || !on_phone_forget || !usb_bond_erase_failed_))
      return "@error factory-reset local requires a failed USB bond erase";
    if (!hal_.storage) return "@error no storage";
    if (local_erase_uncertain_)
      return "@error " + cmd + ": local erase unconfirmed; restart and retry over USB";
    if (cmd == "factory-reset" && on_phone_forget && !local) {
      close_phone_pairing();
      const bool forgotten = on_phone_forget();
      cancel_revoked_recording();
      if (!forgotten) {
        if (usb) {
          usb_bond_erase_failed_ = true;
          return "@error factory-reset: bonds unconfirmed; use factory-reset local to erase only local settings";
        }
        return "@error factory-reset: bond removal unconfirmed; restart and retry over USB";
      }
      usb_bond_erase_failed_ = false;
      on_phone_status(0, false);
    }
    if (cmd == "factory-reset" && !hal_.storage->erase_checked("wifi_undo")) {
      local_erase_uncertain_ = true;
      if (on_phone_forget && !local)
        return "@error factory-reset: phones unpaired but Wi-Fi recovery settings and local credentials remain; restart and retry over USB";
      if (local)
        return "@error factory-reset: Wi-Fi recovery erase failed; Bluetooth bonds unconfirmed; restart and retry over USB";
      return "@error could not clear Wi-Fi recovery settings; restart and retry over USB";
    }
    auto erase = [&](std::string_view key) {
      if (!hal_.storage->erase_checked(key)) local_erase_uncertain_ = true;
    };
    erase("device_key");
    if (cmd == "factory-reset") {
      for (const char* k : kSettingKeys) erase(setting_storage_key(k));
      erase("profile");
      for (const auto& k : profile_.extra_settings) erase(k);
      erase("wifi_nets");
      erase("wifi_fast");  // where the last access point was (drivers/wifi_fast.hpp)
      for (const char* k : kTailnetKeys) erase(k);
      if (on_tailnet_forget && !on_tailnet_forget()) {
        std::string error = local ? "@error factory-reset: tailnet erase not scheduled; Bluetooth bonds unconfirmed"
                                  : "@error factory-reset: tailnet identity erase not scheduled";
        if (local_erase_uncertain_) return error + "; local erase incomplete; restart and retry over USB";
        return error + "; retry reset";
      }
      if (local) {
        if (local_erase_uncertain_)
          return "@error factory-reset: local erase incomplete; Bluetooth bonds unconfirmed; restart and retry over USB";
        return "@error factory-reset: local settings erased; Bluetooth bonds unconfirmed; restart and retry over USB";
      }
    }
    if (local_erase_uncertain_)
      return "@error " + cmd + ": local erase incomplete; restart and retry over USB before transferring the device";
    return "@ok " + cmd + " (restart the device to apply)";
  }
  return "@error unknown command (try: help)";
}

}  // namespace hg
