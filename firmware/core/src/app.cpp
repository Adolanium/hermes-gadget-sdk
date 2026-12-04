#include "hg/app.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "hg/crypto.hpp"
#include "hg/protocol.hpp"

namespace hg {
namespace {

constexpr uint32_t kBootScreenMs = 800;
constexpr uint32_t kConnectTimeoutMs = 10000;
constexpr uint32_t kHandshakeTimeoutMs = 10000;
constexpr uint32_t kStableSessionMs = 30000;
constexpr uint32_t kMinUtteranceMs = 350;
constexpr uint32_t kMaxUtteranceMs = 60000;  // the hub's default max_utterance_s
constexpr uint32_t kRecordingWaitMs = 45000;
constexpr uint32_t kThinkingTimeoutMs = 180000;
constexpr uint32_t kSettleAfterReplyMs = 6000;
constexpr uint32_t kReplyLingerMs = 20000;    // reply text stays up this long before the mascot returns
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
constexpr size_t kMicChunkSamples = 640;  // 40 ms at 16 kHz per binary frame
constexpr size_t kOtaAckBytes = 16 * 1024;  // a firmware update acknowledges every 16 KB written
constexpr uint32_t kOtaIdleMs = 30000;      // ...and is abandoned when no data comes for this long
constexpr uint32_t kOtaRestartMs = 1000;    // time for ota.done to leave before the restart
constexpr uint32_t kBackoffMs[] = {1000, 2000, 4000, 8000, 15000, 30000};
constexpr size_t kBackoffSteps = sizeof(kBackoffMs) / sizeof(kBackoffMs[0]);

const char* const kSettingKeys[] = {"name", "server", "token", "talk_mode", "volume", "brightness", "screen_timeout", "battery_display", "wifi_ssid", "wifi_pass", "mute",
                                  "end_silence_ms", "recording_cues", "text_size", "language"};

bool is_secret(std::string_view key) { return key == "token" || key == "wifi_pass"; }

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

std::string lower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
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
    {"diag", &App::h_diag},
    {"notice", &App::h_notice},           {"error", &App::h_error},
    {"transcript", &App::h_transcript},   {"prompt", &App::h_prompt},
    {"prompt.close", &App::h_prompt_close}, {"ota.offer", &App::h_ota_offer},
    {"ota.begin", &App::h_ota_begin},     {"ota.end", &App::h_ota_end},
    {"ota.abort", &App::h_ota_abort},
};

App::App(Hal& hal, DeviceProfile profile) : hal_(hal), profile_(std::move(profile)) {}

void App::log(LogLevel level, std::string_view msg) {
  if (hal_.system) hal_.system->log(level, msg);
}

std::string App::setting(std::string_view key, std::string_view fallback) const {
  if (hal_.storage) {
    if (auto v = hal_.storage->get(key)) return *v;
  }
  return std::string(fallback);
}

void App::load_settings() {
  name_ = setting("name", profile_.default_name);
  server_url_ = setting("server", profile_.default_server_url);
  access_token_ = setting("token", profile_.default_access_token);
  talk_mode_ = setting("talk_mode", "hold") == "tap" ? TalkMode::Tap : TalkMode::Hold;
  end_silence_ms_ = static_cast<uint32_t>(std::max(400, std::min(3000, std::atoi(setting("end_silence_ms", "900").c_str()))));
  recording_cues_ = setting("recording_cues", "0") == "1";
  language_ = setting("language", "en") == "es" ? Language::Spanish : Language::English;
  const bool large = setting("text_size", "normal") == "large";
  if (large != large_text_) { scroll_ = 0; card_scroll_ = 0; }
  large_text_ = large;
  if (ui_) ui_->set_large_text(large_text_);
  int vol = std::atoi(setting("volume", "70").c_str());
  volume_ = static_cast<uint8_t>(std::max(0, std::min(100, vol)));
  muted_ = setting("mute", "0") == "1";
  apply_volume();
  brightness_ = static_cast<uint8_t>(std::max(5, std::min(100, std::atoi(setting("brightness", "100").c_str()))));
  // A setting changed over USB lights a dark screen again.
  const bool was_dark = display_sleeping_;
  if (was_dark) hal_.display->set_sleep(false);
  if (hal_.display && hal_.display->info().has_backlight) hal_.display->set_backlight(brightness_);
  screen_timeout_ms_ = static_cast<uint32_t>(std::max(0, std::min(3600, std::atoi(setting("screen_timeout", "0").c_str())))) * 1000;
  const std::string indicator = setting("battery_display", "off");
  battery_display_ = indicator == "icon" ? BatteryIndicator::Icon
                       : indicator == "percentage" ? BatteryIndicator::Percentage
                       : indicator == "both" ? BatteryIndicator::Both : BatteryIndicator::Off;
  activity_at_ = now();
  display_dimmed_ = display_sleeping_ = display_off_by_user_ = false;
  if (was_dark && ui_) ui_->invalidate();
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

void App::begin() {
  // Device key: generated once, persisted, never leaves the device after enrollment.
  std::string stored = setting("device_key");
  if (stored.empty() || !crypto::base64_decode(stored, key_) || key_.size() != 32) {
    key_.assign(32, 0);
    hal_.system->random_bytes(key_.data(), key_.size());
    if (hal_.storage && !hal_.storage->set("device_key", crypto::base64_encode(key_.data(), key_.size())))
      log(LogLevel::Error, "could not save the device key: this identity lasts until the next restart");
    log(LogLevel::Info, "generated a new device key");
  }
  device_id_ = proto::device_id_for_key(key_.data(), key_.size());
  load_settings();
  if (hal_.mic && profile_.recording_alloc) {
    const size_t bytes = RecordingBuffer::bytes_for(kMaxUtteranceMs, profile_.mic_rate);
    if (recording_.reserve(profile_.recording_alloc, bytes))
      log(LogLevel::Info, "recording buffer: " + std::to_string(bytes / 1024) + " KB");
    else
      log(LogLevel::Warn, "not enough PSRAM to keep a recording through a disconnect");
  }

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
      apply_volume();  // a muted speaker stays muted: only the user unmutes it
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
      hal_.display->set_backlight(static_cast<uint8_t>(p));
      brightness_ = static_cast<uint8_t>(p);
      if (hal_.storage && !hal_.storage->set("brightness", std::to_string(p))) log(LogLevel::Warn, "could not save brightness");
      result.set("percent", p);
      return true;
    };
    add_action(std::move(bl));
  }

  if (hal_.display) ui_ = std::make_unique<Ui>(*hal_.display, profile_.touch_screen);
  if (ui_) ui_->set_large_text(large_text_);
  phase_ = Phase::Boot;
  phase_since_ = now();
  boot_until_ = now() + kBootScreenMs;
  update_model();
  char buf[96];
  std::snprintf(buf, sizeof(buf), "device %s ready (board %s, fw %s)", device_id_.c_str(), profile_.board.c_str(),
                profile_.firmware.c_str());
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
  network_up_ = up;
  network_detail_ = std::string(detail);
  if (!up) {
    if (phase_ == Phase::Connecting || phase_ == Phase::Handshake || phase_ == Phase::Online) {
      hal_.transport->close();
      drop_session("network lost");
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

void App::connect_now() {
  reconnect_pending_ = false;
  if (server_url_.empty()) {
    fatal_ = tr("No Hermes server configured");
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

void App::drop_session(std::string_view reason) {
  reading_paused_ = false;
  quick_controls_open_ = false;
  last_close_ = std::string(reason);
  if (ota_busy()) {
    if (ota_ == Ota::Receiving) hal_.updater->abort();
    ota_reset();
    log(LogLevel::Warn, "firmware update abandoned: the connection dropped");
  }
  const bool keep_recording = recording_state_ != Recording::None;
  if (keep_recording) {
    recording_started_ = false;
    recording_.rewind();
    if (recording_state_ == Recording::Uploading && !recording_deadline_)
      recording_deadline_ = now() + kRecordingWaitMs;
  } else {
    if (mode_ == Mode::Listening && hal_.mic) hal_.mic->stop();
    mode_ = Mode::Idle;
  }
  stop_playback();
  overlay_ = Overlay::None;
  image_stream_ = -1;
  clear_prompt();
  transport_active_ = false;
  schedule_reconnect();
  online_since_ = 0;
  phase_ = network_up_ ? Phase::Connecting : Phase::NoNetwork;
  phase_since_ = now();
}

void App::on_transport_open() {
  if (!transport_active_ || phase_ != Phase::Connecting) return;
  phase_ = Phase::Handshake;
  phase_since_ = now();
  last_rx_ = now();
  send_hello();
  update_model();
}

void App::on_transport_closed(std::string_view reason) {
  // Closes we initiated (timeouts, reconfiguration) were already handled.
  if (!transport_active_) return;
  log(LogLevel::Warn, std::string("connection closed: ") + std::string(reason));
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
    d.set("width", di.width).set("height", di.height).set("color", true).set("charset", "utf8-es");
    if (di.round) d.set("shape", "round");
    if (ui_) {
      const UiLayout& l = ui_->layout();
      d.set("text_cols", l.body_cols).set("text_rows", l.body_rows);
      json::Value img = json::Value::object();
      img.set("width", ui_->area().width).set("height", l.main_h).set("format", "rgb565");
      d.set("image", img);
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
    caps.set("speaker", s);
  }
  json::Value inputs = json::Value::array();
  inputs.push("talk");
  if (profile_.touch_screen) inputs.push("touch");
  if (profile_.has_cancel_button) inputs.push("cancel");
  if (profile_.has_scroll_buttons) inputs.push("up").push("down");
  caps.set("inputs", inputs);
  caps.set("talk_mode", talk_mode_ == TalkMode::Tap ? "tap" : "hold");
  if (hal_.updater) {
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
  if (!access_token_.empty()) hello.set("token", access_token_);
  send(hello);
  sensors_dirty_ = false;
}

void App::on_transport_text(std::string_view text) {
  last_rx_ = now();
  json::Value msg;
  std::string err;
  if (!json::parse(text, msg, &err) || !msg.is_object()) {
    log(LogLevel::Warn, "dropping malformed frame: " + err);
    return;
  }
  const std::string& type = msg["type"].as_string();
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
  int hb = static_cast<int>(m["heartbeat_s"].as_int(20));
  heartbeat_ms_ = static_cast<uint32_t>(std::max(5, std::min(300, hb))) * 1000u;
  if (paired_) {
    pairing_code_.clear();
    pairing_command_.clear();
  } else if (recording_state_ != Recording::None) {
    h_unpaired(m);
  }
  log(LogLevel::Info, paired_ ? "online (paired)" : "online (waiting for pairing approval)");
  // A freshly installed firmware has reached Hermes, so it can take the next update: keep it.
  if (hal_.updater && hal_.updater->pending_verify()) {
    hal_.updater->confirm();
    log(LogLevel::Info, "new firmware " + profile_.firmware + " reached Hermes; keeping it");
  }
}

void App::h_pairing(const json::Value& m) {
  paired_ = false;
  pairing_code_ = m["code"].as_string();
  pairing_command_ = m["command"].as_string();
}

void App::h_paired(const json::Value&) {
  paired_ = true;
  pairing_code_.clear();
  pairing_command_.clear();
  set_hint_flash(tr("Paired with Hermes"));
}

void App::h_unpaired(const json::Value&) {
  paired_ = false;
  if (mode_ == Mode::Listening && hal_.mic) hal_.mic->stop();
  discard_recording("unpaired");
  mode_ = Mode::Idle;
  stop_playback();
}

// --------------------------------------------------------------------------
// Conversation

bool App::can_talk() const { return phase_ == Phase::Online && paired_ && ota_ != Ota::Receiving; }

void App::h_turn_start(const json::Value& m) {
  if (recording_state_ != Recording::None) return;
  reading_paused_ = false;
  wake_for_activity();
  active_turn_ = m["turn"].as_string();
  turn_done_ = false;
  reply_final_ = false;
  last_turn_rx_ = now();
  if (mode_ != Mode::Listening) {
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
  if (recording_state_ != Recording::None) return;
  const std::string& turn = m["turn"].as_string();
  if (!active_turn_.empty() && !turn.empty() && turn != active_turn_) return;
  turn_done_ = true;
  last_turn_rx_ = now();
  if (m["outcome"].as_string() == "failure" && reply_.empty()) {
    notice_ = tr("Hermes could not complete that request");
    notice_until_ = now() + 8000;
  }
  if (mode_ == Mode::Thinking) {
    mode_ = reply_.empty() ? Mode::Idle : Mode::Responding;
    mode_since_ = now();
  }
}

void App::h_status(const json::Value& m) {
  if (recording_state_ != Recording::None) return;
  status_ = m["text"].as_string();
  last_turn_rx_ = now();
}

void App::h_transcript(const json::Value& m) {
  if (recording_state_ != Recording::None) return;
  // What speech-to-text heard; shown as the user's line while Hermes works.
  user_echo_ = m["text"].as_string();
  last_turn_rx_ = now();
  if (status_ == tr("Sending...")) status_.clear();
}

void App::h_reply_delta(const json::Value& m) {
  wake_for_activity();
  if (mode_ == Mode::Listening || recording_state_ == Recording::Uploading) return;
  reply_ = m["text"].as_string();
  scroll_ = -1;
  last_turn_rx_ = now();
  if (mode_ != Mode::Responding) {
    mode_ = Mode::Responding;
    mode_since_ = now();
  }
}

void App::h_reply(const json::Value& m) {
  wake_for_activity();
  last_turn_rx_ = now();
  const std::string& text = m["text"].as_string();
  if (m["interim"].as_bool()) {
    status_ = text;
    return;
  }
  if (mode_ == Mode::Listening || recording_state_ == Recording::Uploading) return;
  reply_ = text;
  reply_final_ = true;
  reading_paused_ = false;
  scroll_ = 0;  // a finished reply is read from the top
  page_at_ = now() + page_dwell_ms();
  status_.clear();
  mode_ = Mode::Responding;
  mode_since_ = now();
}

void App::h_audio_start(const json::Value& m) {
  close_wifi_setup();
  wake_for_activity();
  if (settings_open()) close_settings();
  if (!hal_.speaker || mode_ == Mode::Listening || recording_state_ == Recording::Uploading) return;
  uint32_t rate = static_cast<uint32_t>(m["rate"].as_int(profile_.speaker_rate));
  if (m["format"].str_or("pcm16") != "pcm16") {
    log(LogLevel::Warn, "unsupported audio format");
    return;
  }
  if (!hal_.speaker->begin(rate)) {
    log(LogLevel::Warn, "speaker refused stream");
    return;
  }
  in_stream_ = static_cast<int>(m["stream"].as_int(0));
  last_turn_rx_ = now();
  status_.clear();  // audible reply: the working-state phrase is over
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
  recording_cue_pending_ = false;
  if (hal_.speaker && (in_stream_ >= 0 || hal_.speaker->busy())) hal_.speaker->abort();
  in_stream_ = -1;
}

bool App::speaking() const { return hal_.speaker && (in_stream_ >= 0 || hal_.speaker->busy()); }

void App::on_transport_binary(const uint8_t* data, size_t len) {
  last_rx_ = now();
  proto::BinaryFrame f;
  if (!proto::parse_binary(data, len, f)) return;
  if (f.channel == proto::Channel::Firmware) {
    const Ota before = ota_;
    ota_chunk(f.stream, f.seq, f.payload, f.payload_len);
    if (ota_ != before) update_model();  // a failed chunk ends the update screen
    return;
  }
  if (f.channel == proto::Channel::Audio) {
    if (in_stream_ < 0 || f.stream != in_stream_ || !hal_.speaker) return;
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
  wake_for_activity();
  card_title_ = m["title"].as_string();
  card_body_ = m["body"].as_string();
  card_scroll_ = 0;
  page_at_ = now() + page_dwell_ms();
  double ttl = m["ttl_s"].as_number(kDefaultCardMs / 1000.0);
  overlay_ = Overlay::Card;
  overlay_until_ = ttl <= 0 ? 0 : now() + static_cast<uint32_t>(ttl * 1000);
}

void App::h_image_start(const json::Value& m) {
  close_wifi_setup();
  wake_for_activity();
  if (settings_open()) close_settings();
  if (!hal_.display || !ui_) return;
  const UiLayout& l = ui_->layout();
  const DisplayInfo& di = ui_->area();
  image_w_ = static_cast<int>(m["width"].as_int(0));
  image_h_ = static_cast<int>(m["height"].as_int(0));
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
  quick_controls_open_ = false;
  close_wifi_setup();
  wake_display();
  if (settings_open()) close_settings();
  const std::string& id = m["id"].as_string();
  if (id.empty()) return;
  prompt_id_ = id;
  prompt_title_ = m["title"].as_string();
  prompt_text_ = m["text"].as_string();
  prompt_since_ = now();
  double ttl = m["ttl_s"].as_number(0);
  prompt_until_ = ttl <= 0 ? 0 : now() + static_cast<uint32_t>(ttl * 1000);
}

void App::h_prompt_close(const json::Value& m) {
  const std::string& id = m["id"].as_string();
  if (id.empty() || id == prompt_id_) clear_prompt();
}

bool App::prompt_showing() const { return !prompt_id_.empty() && mode_ != Mode::Listening; }

bool App::prompt_armed(uint32_t pressed_at) const {
  // Guards against a press meant for something else landing on a question that just appeared.
  return static_cast<int32_t>(pressed_at - prompt_since_) >= static_cast<int32_t>(kPromptArmMs);
}

void App::answer_prompt(bool yes) {
  if (prompt_id_.empty()) return;
  json::Value reply = proto::message("prompt.reply");
  reply.set("id", prompt_id_).set("answer", yes ? "yes" : "no");
  send(reply);
  clear_prompt();
  last_turn_rx_ = now();  // Hermes resumes the turn from here
  set_hint_flash(yes ? tr("Answered: yes") : tr("Answered: no"));
}

void App::clear_prompt() {
  prompt_id_.clear();
  prompt_title_.clear();
  prompt_text_.clear();
  prompt_until_ = 0;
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

void App::h_diag(const json::Value& m) {
  const auto& id = m["id"].as_string();
  if (phase_ != Phase::Online || !paired_ || id.empty() || id.size() > 64) return;
  json::Value response = proto::message("diag");
  response.set("id", id);
  if (mode_ == Mode::Listening || recording_state_ == Recording::Uploading || ota_busy()) {
    response.set("error", "Finish the recording or update before collecting diagnostics.");
  } else {
    std::string log_text = recent_log ? recent_log() : std::string();
    constexpr size_t limit = 16 * 1024;
    if (log_text.size() > limit) {
      const size_t cut = log_text.size() - limit;
      const size_t next_line = log_text.find('\n', cut);
      log_text.erase(0, next_line == std::string::npos ? cut : next_line + 1);
    }
    response.set("report", diag_value()).set("log", log_text);
  }
  send(response);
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

void App::on_button(Button button, bool pressed) {
  if (quick_controls_open_) {
    if (button == Button::Cancel && !pressed) close_quick_controls();
    return;
  }
  if (!wifi_setup_text_.empty()) {
    if (button == Button::Cancel && !pressed) close_wifi_setup();
    return;
  }
  const auto bit = static_cast<uint8_t>(1u << static_cast<unsigned>(button));
  if (pressed && wake_display()) { wake_buttons_ |= bit; return; }
  if (wake_buttons_ & bit) {
    if (!pressed) wake_buttons_ &= static_cast<uint8_t>(~bit);
    return;
  }
  if (button == Button::Talk) {
    talk_held_ = pressed;
    if (pressed) talk_down_at_ = now();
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
  switch (button) {
    case Button::Talk:
      if (pressed) {
        if (talk_release_pending_ && mode_ == Mode::Listening) {
          // The key only slipped: the same recording goes on.
          talk_release_pending_ = false;
          log(LogLevel::Info, "talk key slipped for " + std::to_string(now() - talk_up_at_) + " ms; still held");
          break;
        }
        if (cancel_held_) return;  // wait for the local settings chord
        if (mode_ == Mode::Listening) {
          if (hands_free_) finish_listening();
          return;
        }
        if (!can_talk()) {
          set_hint_flash(phase_ == Phase::Online ? tr("Approve pairing first") : tr("Not connected to Hermes"));
          return;
        }
        if (prompt_showing()) {
          if (prompt_armed(now())) answer_prompt(true);
          break;
        }
        start_listening(talk_mode_ == TalkMode::Tap);
      } else if (mode_ == Mode::Listening && !hands_free_) {
        if (profile_.talk_release_grace_ms) {
          // tick() ends the recording unless TALK comes back in time.
          talk_release_pending_ = true;
          talk_up_at_ = now();
        } else {
          release_talk(now());
        }
      }
      break;
    case Button::Cancel:
      // Short press acts on release; holding past kNewSessionHoldMs starts a new session
      // instead (fired from tick(), so the user gets feedback without letting go).
      if (pressed) {
        cancel_held_ = true;
        cancel_down_at_ = now();
        cancel_long_fired_ = false;
        if ((talk_held_ || talk_release_pending_) && mode_ == Mode::Listening) cancel_listening("cancelled");
        return;
      }
      if (!cancel_held_) return;
      cancel_held_ = false;
      if (cancel_long_fired_) return;
      if (prompt_showing()) {
        if (prompt_armed(cancel_down_at_)) answer_prompt(false);
      } else if (mode_ == Mode::Listening) cancel_listening("cancelled");
      else if (overlay_ != Overlay::None) dismiss_overlay();
      else if (mode_ == Mode::Thinking || mode_ == Mode::Responding) cancel_turn();
      else if (reading_paused_) {
        reading_paused_ = false;
        reply_until_ = now();
      }
      if (hint_flash_.rfind(tr("New session in "), 0) == 0) hint_flash_until_ = now();
      break;
    case Button::Up:
    case Button::Down:
      if (!pressed) break;
      if (prompt_showing()) break;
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

bool App::speaker_button_hit(int x, int y) const {
  return ui_ && model_.speaker_button && ui_->speaker_hit(x, y);
}

void App::on_speaker_button(SpeakerTouch touch) {
  speaker_pressed_ = touch == SpeakerTouch::Down || touch == SpeakerTouch::Hold;
  if (touch == SpeakerTouch::Hold) {
    muted_ = !muted_;
    if (hal_.storage && !hal_.storage->set("mute", muted_ ? "1" : "0")) log(LogLevel::Warn, "could not save mute");
    apply_volume();
    set_hint_flash(muted_ ? tr("Speaker off") : tr("Speaker on"));
  } else if (touch == SpeakerTouch::Tap) {
    open_quick_controls();
  }
  update_model();
}

void App::apply_volume() {
  if (hal_.speaker) hal_.speaker->set_volume(muted_ ? 0 : volume_);
}

ReadingControl App::reading_control_hit(int x, int y) const {
  return ui_ && !display_sleeping_ ? ui_->reading_hit(model_, x, y) : ReadingControl::None;
}

void App::on_reading_control(ReadingControl control) {
  // A prompt, settings or another turn may have replaced the reply while the
  // finger was down. Consuming that touch must never answer or start recording.
  if (model_.reading == Reading::None || control == ReadingControl::None) return;
  if ((control == ReadingControl::Recall) != (model_.reading == Reading::Recall)) return;
  if (wake_display()) return;
  if (control == ReadingControl::Recall) {
    scroll_ = 0;
    reading_paused_ = true;
  } else if (control == ReadingControl::TogglePause) {
    reading_paused_ = !reading_paused_;
  } else {
    const int step = std::max(1, ui_->body_rows(model_) - 1);
    scroll_body(control == ReadingControl::Previous ? -step : step);
    reading_paused_ = true;
  }
  // Resuming grants a full page's reading time, and at least the usual time
  // before returning to the mascot, even after a long pause.
  page_at_ = now() + page_dwell_ms();
  reply_until_ = now() + kReplyLingerMs;
  update_model();
}

void App::start_listening(bool hands_free) {
  quick_controls_open_ = false;
  stop_playback();
  dismiss_overlay();
  if (!hal_.mic || !hal_.mic->start(profile_.mic_rate)) {
    set_hint_flash(tr("Microphone unavailable"));
    return;
  }
  discard_recording("replaced");
  hands_free_ = hands_free;
  talk_release_pending_ = false;
  mic_stream_ = static_cast<uint8_t>(mic_stream_ % 250 + 1);
  mic_seq_ = 0;
  request_id_ = next_id('a');
  level_ = 0;
  Vad::Config vc;
  vc.sample_rate = profile_.mic_rate;
  vc.end_silence_ms = end_silence_ms_;
  vad_.reset(vc);
  recording_cue_pending_ = play_recording_cue(true);
  recording_cue_at_ = now();
  if (recording_.ready()) recording_state_ = Recording::Capturing;
  recording_started_ = send_audio_start();
  mode_ = Mode::Listening;
  mode_since_ = now();
  reading_paused_ = false;
  reply_final_ = false;
  reply_.clear();
  status_.clear();
  user_echo_.clear();
  scroll_ = -1;
}

void App::release_talk(uint32_t released_at) {
  if (released_at - mode_since_ < kMinUtteranceMs) {
    cancel_listening("too short");
    set_hint_flash(profile_.touch_screen ? tr("Hold the screen while speaking")
                                         : tr("Hold ") + profile_.talk_label + tr(" while speaking"));
  } else {
    finish_listening();
  }
}

void App::finish_listening() {
  if (recording_cue_pending_) stop_playback();
  if (hal_.mic) hal_.mic->stop();
  recording_duration_ms_ = now() - mode_since_;
  if (recording_state_ == Recording::Capturing) {
    recording_state_ = Recording::Uploading;
    if (!recording_started_) recording_deadline_ = now() + kRecordingWaitMs;
  } else {
    json::Value end = proto::message("audio.end");
    end.set("id", request_id_).set("stream", mic_stream_).set("duration_ms", recording_duration_ms_);
    if (!send(end)) {
      mode_ = Mode::Idle;
      notice_ = tr("Couldn't send the recording");
      notice_until_ = now() + 8000;
      return;
    }
  }
  mode_ = Mode::Thinking;
  mode_since_ = now();
  last_turn_rx_ = now();
  status_ = tr("Sending...");
  play_recording_cue(false);
  pump_recording();
}

void App::cancel_listening(std::string_view why) {
  if (recording_cue_pending_) stop_playback();
  if (hal_.mic) hal_.mic->stop();
  if (recording_state_ != Recording::None) {
    discard_recording(why);
  } else {
    json::Value c = proto::message("audio.cancel");
    c.set("id", request_id_).set("stream", mic_stream_).set("reason", why);
    send(c);
  }
  mode_ = Mode::Idle;
  mode_since_ = now();
}

bool App::send_audio_start() {
  json::Value start = proto::message("audio.start");
  start.set("id", request_id_).set("stream", mic_stream_).set("rate", profile_.mic_rate)
      .set("format", "pcm16").set("mode", hands_free_ ? "tap" : "hold");
  return send(start);
}

bool App::send_mic_frame(const void* samples, size_t size) {
  frame_buf_.resize(proto::kBinaryHeader + size);
  proto::write_binary_header(frame_buf_.data(), proto::Channel::Audio, mic_stream_, mic_seq_);
  std::memcpy(frame_buf_.data() + proto::kBinaryHeader, samples, size);
  if (!hal_.transport->send_binary(frame_buf_.data(), frame_buf_.size())) return false;
  ++mic_seq_;
  return true;
}

void App::pump_recording() {
  if (recording_state_ == Recording::None || !can_talk()) return;
  if (!recording_started_) {
    mic_seq_ = 0;
    if (!send_audio_start()) return;
    recording_started_ = true;
  }
  const bool finished = recording_state_ == Recording::Uploading;
  constexpr size_t chunk = kMicChunkSamples * sizeof(int16_t);
  for (unsigned i = 0; i < 8 && (recording_.unsent() >= chunk || (finished && recording_.unsent())); ++i) {
    const size_t size = std::min(chunk, recording_.unsent());
    if (!send_mic_frame(recording_.next(), size)) return;
    recording_.advance(size);
  }
  if (!finished || recording_.unsent()) return;
  json::Value end = proto::message("audio.end");
  end.set("id", request_id_).set("stream", mic_stream_).set("duration_ms", recording_duration_ms_);
  if (!send(end)) return;
  recording_.clear();
  recording_state_ = Recording::None;
  recording_started_ = false;
  recording_deadline_.reset();
  last_turn_rx_ = now();
}

void App::discard_recording(std::string_view why) {
  if (recording_state_ == Recording::None) return;
  if (recording_started_ && can_talk()) {
    json::Value cancel = proto::message("audio.cancel");
    cancel.set("id", request_id_).set("stream", mic_stream_).set("reason", why);
    send(cancel);
  }
  recording_.clear();
  recording_state_ = Recording::None;
  recording_started_ = false;
  recording_deadline_.reset();
}

void App::start_new_session() {
  quick_controls_open_ = false;
  if (!can_talk()) {
    set_hint_flash(tr("Not connected to Hermes"));
    return;
  }
  if (mode_ == Mode::Listening) cancel_listening("new session");
  discard_recording("new session");
  stop_playback();
  dismiss_overlay();
  clear_prompt();
  send(proto::message("session.new"));
  reading_paused_ = false;
  reply_final_ = false;
  reply_.clear();
  user_echo_.clear();
  status_ = tr("Starting a new session");
  scroll_ = -1;
  mode_ = Mode::Thinking;
  mode_since_ = now();
  last_turn_rx_ = now();
  set_hint_flash(tr("New session"));
}

void App::cancel_turn() {
  if (reading_paused_) reply_until_ = now();
  reading_paused_ = false;
  stop_playback();
  if (recording_state_ != Recording::None) discard_recording("cancelled");
  else send(proto::message("cancel"));
  mode_ = Mode::Idle;
  mode_since_ = now();
  set_hint_flash(tr("Cancelled"));
}

void App::on_mic_samples(const int16_t* samples, size_t count) {
  if (hardware_check_ == HardwareCheck::Microphone) {
    level_ = level_percent(rms(samples, count));
    update_model();
    return;
  }
  if (mode_ != Mode::Listening || count == 0) return;
  if (recording_cue_pending_) return;  // don't send the local start cue to STT
  level_ = level_percent(rms(samples, count));
  if (recording_state_ == Recording::Capturing) {
    recording_.append(samples, count);
    pump_recording();
  } else {
    for (size_t off = 0; off < count;) {
      const size_t n = std::min(kMicChunkSamples, count - off);
      if (!send_mic_frame(samples + off, n * sizeof(int16_t))) ++mic_seq_;
      off += n;
    }
  }
  if (hands_free_) {
    Vad::Result r = vad_.feed(samples, count);
    if (r == Vad::Result::EndOfSpeech) {
      finish_listening();
      update_model();
    } else if (r == Vad::Result::NoSpeech) {
      cancel_listening("no speech");
      set_hint_flash(tr("Didn't hear anything"));
      update_model();
    }
  }
}

void App::submit_text(std::string_view text) {
  quick_controls_open_ = false;
  close_wifi_setup();
  wake_display();
  if (settings_open()) close_settings();
  std::string t = trim(text);
  if (t.empty()) return;
  if (!can_talk()) {
    set_hint_flash(tr("Not connected to Hermes"));
    update_model();
    return;
  }
  if (mode_ == Mode::Listening) cancel_listening("replaced by text");
  discard_recording("replaced by text");
  stop_playback();
  dismiss_overlay();
  request_id_ = next_id('t');
  json::Value msg = proto::message("text");
  msg.set("id", request_id_).set("text", t);
  send(msg);
  user_echo_ = t;
  reading_paused_ = false;
  reply_final_ = false;
  reply_.clear();
  status_ = tr("Sending...");
  scroll_ = -1;
  mode_ = Mode::Thinking;
  mode_since_ = now();
  last_turn_rx_ = now();
  update_model();
}

void App::scroll_body(int delta) {
  const bool card = overlay_ == Overlay::Card;
  const std::string& body = card ? card_body_ : reply_;
  if (body.empty() || !ui_) return;
  int& pos = card ? card_scroll_ : scroll_;
  int total = static_cast<int>(wrap_text(body, ui_->layout().body_cols).size());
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
  int* pos = nullptr;
  const std::string* body = nullptr;
  if (model_.screen == Screen::Card) {
    pos = &card_scroll_;
    body = &card_body_;
  } else if ((model_.screen == Screen::Responding || model_.screen == Screen::Ready) && scroll_ >= 0) {
    if (reading_paused_) return false;
    pos = &scroll_;
    body = &reply_;
  }
  if (!pos) return false;
  const int rows = ui_->body_rows(model_);
  const int total = static_cast<int>(wrap_text(*body, ui_->layout().body_cols).size());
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
  notice_ = "Update failed: " + std::string(message);
  notice_until_ = now() + 10000;
}

void App::h_ota_offer(const json::Value& m) {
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
  if (recording_state_ == Recording::Capturing) cancel_listening("firmware update");
  if (recording_state_ == Recording::Uploading) cancel_turn();
  ota_ = Ota::Receiving;
  quick_controls_open_ = false;
  close_wifi_setup();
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
  const uint32_t t = now();
  if (recording_cue_pending_ && (!hal_.speaker->busy() || t - recording_cue_at_ >= 500)) {
    if (hal_.speaker->busy()) hal_.speaker->abort();
    recording_cue_pending_ = false;
  }
  power_tick();
  settings_tick();

  if (phase_ == Phase::Boot && static_cast<int32_t>(t - boot_until_) >= 0) {
    phase_ = network_up_ ? Phase::Connecting : Phase::NoNetwork;
    phase_since_ = t;
    if (network_up_) {
      reconnect_pending_ = true;
      reconnect_at_ = t;
    }
    update_model();
  }

  if (reconnect_pending_ && network_up_ && static_cast<int32_t>(t - reconnect_at_) >= 0) connect_now();

  if (phase_ == Phase::Connecting && !reconnect_pending_ &&
      static_cast<int32_t>(t - phase_since_) > static_cast<int32_t>(kConnectTimeoutMs)) {
    hal_.transport->close();
    drop_session("connect timeout");
    update_model();
  } else if (phase_ == Phase::Handshake && t - phase_since_ > kHandshakeTimeoutMs) {
    hal_.transport->close();
    drop_session("handshake timeout");
    update_model();
  } else if (phase_ == Phase::Online && t - last_rx_ > 3 * heartbeat_ms_) {
    hal_.transport->close();
    drop_session("server silent");
    update_model();
  }

  if (ota_busy() && t - ota_last_rx_ > kOtaIdleMs) {
    ota_fail("timeout", "the update stalled");
    update_model();
  }
  if (ota_ == Ota::Restarting && static_cast<int32_t>(t - ota_restart_at_) >= 0) {
    ota_ = Ota::Idle;  // hardware never returns from restart()
    hal_.updater->restart();
    update_model();
  }

  if (talk_release_pending_ && (mode_ != Mode::Listening || t - talk_up_at_ >= profile_.talk_release_grace_ms)) {
    talk_release_pending_ = false;
    if (mode_ == Mode::Listening) {
      release_talk(talk_up_at_);
      update_model();
    }
  }
  if (mode_ == Mode::Listening && t - mode_since_ > kMaxUtteranceMs) {
    finish_listening();
    update_model();
  }
  if (!recording_started_ && recording_deadline_ && static_cast<int32_t>(t - *recording_deadline_) >= 0) {
    discard_recording("reconnect timed out");
    mode_ = Mode::Idle;
    notice_ = tr("Couldn't send the recording");
    notice_until_ = t + 8000;
    update_model();
  }
  pump_recording();
  if (!prompt_id_.empty()) last_turn_rx_ = t;  // Hermes is waiting for the user, not stuck
  if (mode_ == Mode::Thinking && t - last_turn_rx_ > kThinkingTimeoutMs) {
    discard_recording("upload timed out");
    mode_ = Mode::Idle;
    notice_ = tr("No reply from Hermes");
    notice_until_ = t + 8000;
    update_model();
  }
  if (mode_ == Mode::Responding && !speaking()) {
    bool settled = turn_done_ || (reply_final_ && t - last_turn_rx_ > kSettleAfterReplyMs);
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
  if (notice_until_ && static_cast<int32_t>(t - notice_until_) >= 0) {
    notice_.clear();
    notice_until_ = 0;
    update_model();
  }
  if (cancel_held_ && !talk_held_ && !settings_open() && !cancel_long_fired_ && !prompt_showing()) {
    uint32_t held = t - cancel_down_at_;
    if (held >= kNewSessionHoldMs) {
      cancel_long_fired_ = true;
      start_new_session();
      update_model();
    } else if (held >= kNewSessionHintMs && can_talk()) {
      uint32_t left = (kNewSessionHoldMs - held + 999) / 1000;
      std::string hint = tr("New session in ") + std::to_string(left) + "s";
      if (hint != hint_flash_) {
        set_hint_flash(std::move(hint));
        update_model();
      }
    }
  }
  if (hint_flash_until_ && static_cast<int32_t>(t - hint_flash_until_) >= 0) {
    hint_flash_.clear();
    hint_flash_until_ = 0;
    update_model();
  }

  if (static_cast<int32_t>(t - page_at_) >= 0) {
    page_at_ = t + page_dwell_ms();
    if (turn_page()) update_model();
  }

  flush_sensors();

  if (t - frame_at_ >= kFrameMs) {
    frame_at_ = t;
    ++model_.frame;
    update_model();
  }
}

void App::update_model() {
  UiModel& m = model_;
  const std::string cancel = tr(profile_.cancel_label.c_str());
  m.title = name_;
  m.code.clear();
  m.detail.clear();
  m.body.clear();
  m.yes.clear();
  m.no.clear();
  m.qr = nullptr;
  m.hero = false;
  m.caption_lines = 1;
  m.scroll = scroll_;
  m.level = level_;
  m.speaking = speaking();
  m.color_test = false;
  m.reading = Reading::None;
  m.language = language_;
  m.volume = volume_;
  m.large_text = large_text_;
  m.speaker_button = profile_.touch_screen && hal_.speaker;  // drawn on the conversation screens
  m.muted = muted_;
  m.speaker_pressed = speaker_pressed_;
  m.talk_edge = profile_.talk_key.edge;
  m.talk_dy = profile_.talk_key.dy;
  m.power_edge = profile_.power_key.edge;
  m.power_dy = profile_.power_key.dy;
  m.settings_hold = settings_hold_live();
  m.battery = -1;
  m.battery_charging = m.battery_low = false;
  m.battery_icon = battery_display_ != BatteryIndicator::Percentage;
  m.battery_text = battery_display_ != BatteryIndicator::Icon;
  m.usb_power = false;
  if (power_status_) m.usb_power = battery_display_ != BatteryIndicator::Off &&
      power_status_->battery_present == false && power_status_->external_power == true;
  if (battery_display_ != BatteryIndicator::Off && battery_readable()) {
    const auto& p = *power_status_;
    m.battery = static_cast<int8_t>(std::min<int>(*p.battery_percent, 100));
    m.battery_charging = p.charging == true;
    m.battery_low = *p.battery_percent <= 10 && p.external_power == false;
  }

  switch (phase_) {
    case Phase::NoNetwork:
    case Phase::Boot: m.link = Link::Offline; break;
    case Phase::Connecting:
    case Phase::Handshake: m.link = network_up_ ? Link::Connecting : Link::Offline; break;
    case Phase::Online: m.link = Link::Online; break;
  }
  if (m.link == Link::Offline && network_up_) m.link = Link::Network;
  if (!wifi_setup_text_.empty()) {
    m.screen = Screen::Setup;
    m.headline = tr("Wi-Fi setup");
    m.detail = tr("Connect your phone");
    m.body = wifi_setup_text_;
    m.qr = wifi_setup_qr_.ok() ? &wifi_setup_qr_ : nullptr;
    m.scroll = 0;
    m.hint = profile_.touch_screen ? tr("Swipe down to close") : cancel + tr(" to close");
    if (ui_) ui_->render(m);
    return;
  }
  if (settings_open()) {
    settings_model();
    if (ui_ && !display_sleeping_) ui_->render(m);
    return;
  }

  const std::string talk = profile_.talk_label;
  const bool holding_recording = recording_state_ != Recording::None && phase_ != Phase::Online;
  if (phase_ == Phase::Boot) {
    m.screen = Screen::Boot;
    m.hero = true;
    m.headline = "Hermes";
    m.detail = tr("starting - fw ") + profile_.firmware;
    m.hint = device_id_;
  } else if (ota_ == Ota::Receiving || ota_ == Ota::Restarting) {
    m.screen = Screen::Updating;
    m.hero = true;
    m.caption_lines = 2;
    const std::string version = ota_version_.empty() ? std::string("new firmware") : "firmware " + ota_version_;
    if (ota_ == Ota::Restarting) {
      m.headline = tr("Restarting");
      m.detail = tr("Installed ") + version;
    } else {
      m.headline = tr("Updating");
      unsigned pct = ota_size_ ? static_cast<unsigned>(static_cast<uint64_t>(ota_received_) * 100 / ota_size_) : 0;
      m.detail = version + ": " + std::to_string(pct) + tr("% of ") + std::to_string((ota_size_ + 1023) / 1024) + " KB";
    }
    m.hint = tr("keep the power on");
  } else if (!fatal_.empty()) {
    m.screen = Screen::Error;
    m.hero = true;
    m.caption_lines = kCaptionLines;
    m.headline = tr("Setup needed");
    m.detail = fatal_ + "\n" + (server_url_.empty() ? "Serial console: set server ws://<host>:8765/gadget"
                                                     : "Server: " + server_url_);
    m.hint = "see docs/getting-started.md";
  } else if (phase_ == Phase::NoNetwork && !holding_recording) {
    m.screen = Screen::Offline;
    m.hero = true;
    m.caption_lines = 2;
    m.headline = tr("No network");
    m.detail = network_detail_.empty() ? tr("Waiting for Wi-Fi") : network_detail_;
    m.hint = tr("configure Wi-Fi via serial");
  } else if ((phase_ == Phase::Connecting || phase_ == Phase::Handshake) && !holding_recording) {
    m.screen = Screen::Connecting;
    m.hero = true;
    m.caption_lines = kCaptionLines;
    m.headline = phase_ == Phase::Handshake ? tr("Authenticating") : tr("Connecting to Hermes");
    m.detail = server_url_;
    if (!last_close_.empty() && attempts_ > 1) m.detail += "\nError: " + last_close_;
    char buf[48];
    if (reconnect_pending_) {
      uint32_t wait = static_cast<int32_t>(reconnect_at_ - now()) > 0 ? (reconnect_at_ - now() + 999) / 1000 : 0;
      std::snprintf(buf, sizeof(buf), tr("retry in %lus"), static_cast<unsigned long>(wait));
    } else {
      std::snprintf(buf, sizeof(buf), tr("attempt %d"), attempts_);
    }
    m.hint = buf;
  } else if (!paired_ && !holding_recording) {
    m.screen = Screen::Pairing;
    m.hero = true;
    m.caption_lines = kCaptionLines;
    if (!pairing_code_.empty()) {
      m.code = pairing_code_;
      m.headline = tr("Pairing code ") + pairing_code_;
      m.detail = tr("On the Hermes host, run: ") + pairing_command_;
    } else {
      m.headline = tr("Pair this device");
      m.detail = tr("Asking Hermes for a pairing code...");
    }
    m.hint = tr("waiting for approval");
  } else if (mode_ == Mode::Listening) {
    m.screen = Screen::Listening;
    m.hero = true;
    m.headline = tr("Listening");
    m.detail = hands_free_ ? tr("Speak now - pause to send")
               : profile_.touch_screen ? tr("Lift your finger to send") : tr("Release ") + talk + tr(" to send");
    if (holding_recording) m.detail = tr("Offline, still recording");
    m.hint = cancel + tr(" to discard");
  } else if (!prompt_id_.empty()) {
    m.screen = Screen::Prompt;
    m.hero = true;
    m.caption_lines = kPromptLines;
    m.headline = prompt_title_.empty() ? tr("Hermes asks") : prompt_title_;
    m.detail = prompt_text_;
    m.yes = profile_.touch_screen ? tr("Tap: Yes") : talk + tr(": Yes");
    if (profile_.has_cancel_button) m.no = profile_.touch_screen ? tr("Swipe: No") : cancel + tr(": No");
    m.hint = tr("Hermes is waiting for you");
  } else if (overlay_ == Overlay::Image) {
    m.screen = Screen::Image;
    m.headline = tr("Image");
    m.hint = cancel + tr(" to close");
  } else if (overlay_ == Overlay::Card) {
    m.screen = Screen::Card;
    m.headline = card_title_.empty() ? "Hermes" : card_title_;
    m.hint = cancel + tr(" to close");
    // A short card is a caption under the mascot; a long one gets the text layout and pages.
    m.hero = !ui_ || static_cast<int>(wrap_text(card_body_, ui_->layout().hero_cols).size()) <= kCaptionLines;
    if (m.hero) {
      m.caption_lines = kCaptionLines;
      m.detail = card_body_;
    } else {
      m.body = card_body_;
      m.scroll = card_scroll_;
    }
  } else if (mode_ == Mode::Thinking) {
    m.screen = Screen::Thinking;
    m.hero = true;
    m.headline = tr("Thinking");
    // The live status phrase when Hermes sends one, else what speech-to-text heard.
    m.detail = holding_recording ? tr("Reconnecting to send...") : status_;
    if (!user_echo_.empty()) {
      m.body = "\"" + user_echo_ + "\"";
      if (m.detail.empty()) m.detail = m.body;
    }
    m.hint = cancel + tr(" to stop");
  } else if (mode_ == Mode::Responding) {
    m.screen = Screen::Responding;
    m.headline = m.speaking ? tr("Speaking") : "Hermes";
    m.detail = status_;
    m.body = reply_;
    m.hint = profile_.touch_screen ? tr("Hold to reply") : talk + tr(" to reply");
    // Spoken audio can start before the text arrives: let the mascot talk meanwhile.
    m.hero = reply_.empty();
  } else {
    m.screen = Screen::Ready;
    m.headline = tr("Ready");
    m.body = reply_;
    m.hint = profile_.touch_screen ? (talk_mode_ == TalkMode::Tap ? tr("Tap the screen to talk") : tr("Hold the screen to talk"))
                                   : (talk_mode_ == TalkMode::Tap ? tr("tap ") : tr("hold ")) + talk + tr(" to talk");
    bool showing_reply = !reply_.empty() && (reading_paused_ || static_cast<int32_t>(reply_until_ - now()) > 0);
    m.hero = !showing_reply;
    if (m.hero) {
      m.headline = tr("Hi, I'm Hermes");
      m.detail = reply_.empty() || !profile_.has_scroll_buttons ? tr("Ask me anything") : tr("UP shows my last reply");
    }
  }
  bool keeps_detail = m.screen == Screen::Pairing || m.screen == Screen::Boot || m.screen == Screen::Prompt;
  if (!notice_.empty() && !keeps_detail) m.detail = notice_;
  if (m.screen == Screen::Ready && m.hero && power_status_ && power_status_->battery_percent &&
      *power_status_->battery_percent <= 10 && power_status_->external_power == false)
    m.detail = tr("Low battery: connect USB");
  if (!hint_flash_.empty()) m.hint = hint_flash_;
  if (quick_controls_open_) {
    m.screen = Screen::Controls;
    m.hero = false;
    m.headline = tr("Controls");
    m.detail.clear();
    m.body.clear();
    m.hint.clear();
  }
  if (profile_.touch_screen && reply_final_ && !reply_.empty() &&
      (m.screen == Screen::Ready || m.screen == Screen::Responding) && hint_flash_.empty()) {
    m.reading = m.hero ? Reading::Recall : (reading_paused_ ? Reading::Paused : Reading::Auto);
    if (m.hero && m.detail == tr("Ask me anything")) m.detail = m.hint;
  }
  if (ui_ && !display_sleeping_) ui_->render(m);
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
      .set("server", server_url_)
      .set("network", network_up_);
  s.set("display_sleeping", display_sleeping_);
  if (hal_.power) s.set("power", power_value());
  if (!pairing_code_.empty()) s.set("pairing_code", pairing_code_);
  if (!prompt_id_.empty()) s.set("prompt", prompt_id_);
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
  if (!last_close_.empty()) conn.set("last_close", last_close_);
  if (online_since_) conn.set("online_s", (now() - online_since_) / 1000);
  r.set("connection", conn);
  r.set("recording_buffer_bytes", static_cast<int64_t>(recording_.capacity()));
  r.set("app", status_value());
  if (on_diag) on_diag(r);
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
  return false;
}

std::string App::console(std::string_view raw) {
  std::string line = trim(raw);
  if (line.empty()) return {};
  size_t sp = line.find(' ');
  std::string cmd = line.substr(0, sp);
  std::string rest = sp == std::string::npos ? std::string() : trim(std::string_view(line).substr(sp + 1));

  if (cmd == "help") {
    std::string keys;
    for (const char* k : kSettingKeys) keys += std::string(" ") + k;
    for (const auto& k : profile_.extra_settings) keys += " " + k;
    return "@help commands: status | diag [log] | get <key> | set <key> <value> | say <text> | talk | release | "
           "cancel | new-session | settings [close] | wifi-setup [close] | yes | no | reconnect | forget-key | factory-reset   keys:" + keys;
  }
  if (cmd == "status") return "@status " + status_json();
  if (cmd == "wifi-setup") {
    if (rest == "close") { close_wifi_setup(); return "@ok Wi-Fi setup closed"; }
    return start_wifi_setup() ? "@ok " + wifi_setup_text_ : "@error Wi-Fi setup unavailable";
  }
  if (cmd == "settings") {
    if (rest == "close") { close_settings(); return "@ok settings closed"; }
    return open_settings() ? "@ok settings" : "@error settings unavailable during a prompt or update";
  }
  if (cmd == "diag" && rest.empty()) return diag_report();
  if (cmd == "diag" && rest == "log") {
    if (!recent_log) return "@error this device keeps no log";
    std::string out = recent_log();
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out + "@log end";
  }
  if (cmd == "get" || cmd == "set") {
    size_t ks = rest.find(' ');
    std::string key = rest.substr(0, ks);
    if (!known_setting(key)) return "@error unknown key";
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
    if (key == "mute" && !value.empty() && value != "0" && value != "1") return "@error mute must be 0 or 1";
    if (key == "end_silence_ms" && !value.empty() &&
        (value.size() > 4 || value.find_first_not_of("0123456789") != std::string::npos ||
         std::atoi(value.c_str()) < 400 || std::atoi(value.c_str()) > 3000))
      return "@error end_silence_ms must be 400..3000";
    if (key == "recording_cues" && !value.empty() && value != "0" && value != "1")
      return "@error recording_cues must be 0 or 1";
    if (key == "text_size" && !value.empty() && value != "normal" && value != "large")
      return "@error text_size must be normal or large";
    if (key == "language" && !value.empty() && value != "en" && value != "es")
      return "@error language must be en or es";
    if (key == "battery_display" && !value.empty() && value != "icon" && value != "percentage" && value != "both" &&
        value != "off")
      return "@error battery_display must be icon, percentage, both or off";
    if (!hal_.storage) return "@error no storage";
    if (value.empty()) hal_.storage->erase(key);
    else if (!hal_.storage->set(key, value)) return "@error could not save " + key;
    load_settings();
    if (key == "server" || key == "token") {
      // Reconnect with the new endpoint or credentials.
      fatal_.clear();
      if (phase_ != Phase::Boot && phase_ != Phase::NoNetwork) {
        hal_.transport->close();
        discard_recording("reconfigured");
        drop_session("reconfigured");
      }
      backoff_ = 0;
      reconnect_pending_ = network_up_;
      reconnect_at_ = now();
    }
    if (on_setting_changed) on_setting_changed(key);
    update_model();
    return "@ok " + key;
  }
  if (cmd == "say") {
    submit_text(rest);
    return "@ok say";
  }
  if (cmd == "talk") {
    on_button(Button::Talk, true);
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
  if (cmd == "new-session") {
    start_new_session();
    update_model();
    return can_talk() ? "@ok new-session" : "@error not connected";
  }
  if (cmd == "reconnect") {
    if (phase_ != Phase::Boot && phase_ != Phase::NoNetwork) {
      hal_.transport->close();
      discard_recording("manual reconnect");
      drop_session("manual reconnect");
    }
    backoff_ = 0;
    reconnect_pending_ = network_up_;
    reconnect_at_ = now();
    update_model();
    return "@ok reconnect";
  }
  if (cmd == "forget-key" || cmd == "factory-reset") {
    if (!hal_.storage) return "@error no storage";
    hal_.storage->erase("device_key");
    if (cmd == "factory-reset") {
      for (const char* k : kSettingKeys) hal_.storage->erase(k);
      for (const auto& k : profile_.extra_settings) hal_.storage->erase(k);
    }
    return "@ok " + cmd + " (restart the device to apply)";
  }
  return "@error unknown command (try: help)";
}

}  // namespace hg
