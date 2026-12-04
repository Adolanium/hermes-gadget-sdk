// Drives hg::App through a fake HAL the way a Hermes gateway would.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "check.hpp"
#include "hg/app.hpp"
#include "hg/crypto.hpp"
#include "hg/protocol.hpp"
#include "hg/qr.hpp"
#include "hg/setup.hpp"
#include "hg/touch.hpp"

using hg::json::Value;

namespace {

struct FakeHal : hg::Display, hg::AudioIn, hg::AudioOut, hg::Transport, hg::Storage, hg::System {
  // System
  uint32_t clock = 1000;
  uint32_t now_ms() override { return clock; }
  void random_bytes(uint8_t* out, size_t len) override {
    for (size_t i = 0; i < len; ++i) out[i] = static_cast<uint8_t>(i);
  }
  void log(hg::LogLevel, std::string_view) override {}

  // Transport
  std::string url;
  int connects = 0, closes = 0;
  std::vector<Value> sent;
  std::vector<std::vector<uint8_t>> sent_binary;
  bool accept_binary = true;
  void connect(const std::string& u, const std::string&) override {
    url = u;
    ++connects;
  }
  bool send_text(std::string_view text) override {
    Value v;
    if (hg::json::parse(text, v)) sent.push_back(v);
    return true;
  }
  bool send_binary(const uint8_t* data, size_t len) override {
    if (!accept_binary) return false;
    sent_binary.emplace_back(data, data + len);
    return true;
  }
  void close() override { ++closes; }

  // Storage
  std::map<std::string, std::string> kv;
  bool storage_full = false;  // every set() fails, as a worn or misconfigured flash would
  std::optional<std::string> get(std::string_view key) override {
    auto it = kv.find(std::string(key));
    if (it == kv.end()) return std::nullopt;
    return it->second;
  }
  bool set(std::string_view key, std::string_view value) override {
    if (storage_full) return false;
    if (key.empty() || key.size() > 15) return false;  // NVS refuses longer keys, as the ESP32 port does
    kv[std::string(key)] = std::string(value);
    return true;
  }
  void erase(std::string_view key) override { kv.erase(std::string(key)); }

  // Display
  int width = 320, height = 240;
  bool round = false;
  int corner_radius = 0;
  bool emissive = false;
  bool backlight = false;
  int brightness = 0, volume = 0;
  std::vector<uint16_t> fb = std::vector<uint16_t>(320 * 240, 0);
  int flushes = 0;
  int flushed_rows = 0;
  hg::DisplayInfo info() const override {
    hg::DisplayInfo d;
    d.width = static_cast<uint16_t>(width);
    d.height = static_cast<uint16_t>(height);
    d.round = round;
    d.corner_radius = static_cast<uint8_t>(corner_radius);
    d.emissive = emissive;
    d.has_backlight = backlight;
    return d;
  }
  void make_round(int diameter) {
    width = height = diameter;
    round = true;
    fb.assign(static_cast<size_t>(diameter * diameter), 0);
  }
  uint16_t* framebuffer() override { return fb.data(); }
  void set_backlight(uint8_t percent) override { brightness = percent; }
  bool asleep = false;
  int sleep_changes = 0;
  int brightness_at_sleep_change = -1;  // the backlight when the panel last slept or woke
  void set_sleep(bool a) override {
    asleep = a;
    ++sleep_changes;
    brightness_at_sleep_change = brightness;
  }
  void flush(uint16_t y0, uint16_t y1) override {
    ++flushes;
    flushed_rows += y1 - y0;
  }

  // Mic
  bool mic_on = false;
  bool start(uint32_t) override { return mic_on = true; }
  void stop() override { mic_on = false; }

  // Speaker
  bool spk_open = false;
  bool spk_drains = false;
  size_t spk_samples = 0;
  bool begin(uint32_t) override { return spk_open = true; }
  void write(const int16_t*, size_t n) override { spk_samples += n; }
  void end() override { if (!spk_drains) spk_open = false; }
  void abort() override { spk_open = false; }
  bool busy() const override { return spk_open; }
  void set_volume(uint8_t percent) override { volume = percent; }

  hg::Hal hal() {
    hg::Hal h;
    h.system = this;
    h.transport = this;
    h.storage = this;
    h.display = this;
    h.mic = this;
    h.speaker = this;
    return h;
  }

  const Value* last(const std::string& type) const {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it)
      if ((*it)["type"].as_string() == type) return &*it;
    return nullptr;
  }

  int count(const std::string& type) const {
    int n = 0;
    for (const auto& m : sent) n += m["type"].as_string() == type;
    return n;
  }
};

struct FakeUpdater : hg::Updater {
  size_t slot = 64 * 1024;
  std::vector<uint8_t> image;
  bool open = false, installed = false, restarted = false, pending = false, confirmed = false;
  bool reject_image = false;
  size_t capacity() const override { return slot; }
  bool begin(size_t, std::string&) override {
    image.clear();
    return open = true;
  }
  bool write(const uint8_t* data, size_t len, std::string&) override {
    image.insert(image.end(), data, data + len);
    return open;
  }
  bool finish(std::string& error) override {
    open = false;
    if (reject_image) error = "not an app image";
    return installed = !reject_image;
  }
  void abort() override { open = false; }
  void restart() override { restarted = true; }
  bool pending_verify() const override { return pending; }
  void confirm() override {
    pending = false;
    confirmed = true;
  }
};

struct Rig {
  FakeHal fake;
  hg::Hal hal = fake.hal();
  hg::App app;

  explicit Rig(const std::string& server = "ws://hermes.local:8765/gadget") : app(hal, profile(server)) {}
  explicit Rig(hg::DeviceProfile p) : app(hal, std::move(p)) {}

  static hg::DeviceProfile touch_profile() {
    hg::DeviceProfile p = profile("ws://hermes.local:8765/gadget");
    p.touch_screen = true;
    p.cancel_label = "Swipe down";
    p.extra_settings = {"touch_cancel"};
    return p;
  }

  static hg::DeviceProfile profile(const std::string& server) {
    hg::DeviceProfile p;
    p.board = "test-board";
    p.firmware = "1.2.3";
    p.default_server_url = server;
    return p;
  }

  void advance(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
      fake.clock += 10;
      app.tick();
    }
  }

  void server(const std::string& json) { app.on_transport_text(json); }

  // Boot, connect, authenticate and (optionally) get approved.
  void bring_online(bool paired) {
    app.begin();
    app.on_network(true, "test-wifi");
    advance(1000);
    app.on_transport_open();
    server(R"({"type":"challenge","nonce":"bm9uY2U=","enrolled":false})");
    server(std::string(R"({"type":"welcome","session":"s1","heartbeat_s":20,"paired":)") +
           (paired ? "true" : "false") + "}");
  }
};

}  // namespace

TEST("app: connects after boot and sends a hello describing the device") {
  Rig r;
  r.app.begin();
  CHECK(r.app.screen() == hg::Screen::Boot);
  r.app.on_network(true, "wifi");
  r.advance(1000);
  CHECK_EQ(r.fake.connects, 1);
  CHECK_EQ(r.fake.url, std::string("ws://hermes.local:8765/gadget"));
  CHECK(r.app.screen() == hg::Screen::Connecting);
  r.app.on_transport_open();
  const Value* hello = r.fake.last("hello");
  CHECK(hello != nullptr);
  if (!hello) return;
  CHECK_EQ((*hello)["proto"].as_int(), int64_t(1));
  CHECK_EQ((*hello)["device_id"].as_string(), r.app.device_id());
  CHECK_EQ((*hello)["board"].as_string(), std::string("test-board"));
  CHECK_EQ((*hello)["caps"]["display"]["width"].as_int(), int64_t(320));
  CHECK_EQ((*hello)["caps"]["mic"]["rate"].as_int(), int64_t(16000));
  CHECK((*hello)["caps"]["speaker"].is_object());
  bool has_volume = false;
  for (const auto& a : (*hello)["actions"].elements()) has_volume |= a["name"].as_string() == "speaker.volume";
  CHECK(has_volume);
}

TEST("app: first contact enrolls the key, later contact proves it with an HMAC") {
  Rig r;
  r.app.begin();
  r.app.on_network(true);
  r.advance(1000);
  r.app.on_transport_open();
  r.server(R"({"type":"challenge","nonce":"abc","enrolled":false})");
  const Value* auth = r.fake.last("auth");
  CHECK(auth && (*auth)["key"].is_string() && !(*auth)["mac"].is_string());
  std::vector<uint8_t> key;
  CHECK(hg::crypto::base64_decode((*auth)["key"].as_string(), key));
  CHECK_EQ(hg::proto::device_id_for_key(key.data(), key.size()), r.app.device_id());

  r.fake.sent.clear();
  r.app.on_transport_closed("bye");
  r.advance(3000);
  r.app.on_transport_open();
  r.server(R"({"type":"challenge","nonce":"n2","enrolled":true})");
  auth = r.fake.last("auth");
  CHECK(auth && !(*auth)["key"].is_string());
  CHECK_EQ((*auth)["mac"].as_string(), hg::proto::auth_mac(key.data(), key.size(), r.app.device_id(), "n2"));
}

TEST("app: the device key persists across restarts") {
  Rig r;
  r.app.begin();
  std::string id = r.app.device_id();
  hg::Hal hal = r.fake.hal();
  hg::App again(hal, Rig::profile("ws://x"));
  again.begin();
  CHECK_EQ(again.device_id(), id);
}

TEST("app: unpaired devices show the pairing code until approved") {
  Rig r;
  r.bring_online(false);
  CHECK(r.app.screen() == hg::Screen::Pairing);
  r.server(R"({"type":"pairing","code":"ABCD2345","command":"hermes pairing approve gadget ABCD2345"})");
  CHECK_EQ(r.app.model().code, std::string("ABCD2345"));
  // Talking is refused while unpaired.
  r.app.on_button(hg::Button::Talk, true);
  CHECK(!r.fake.mic_on);
  r.server(R"({"type":"paired"})");
  CHECK(r.app.screen() == hg::Screen::Ready);
}

TEST("app: push-to-talk streams audio and shows the reply") {
  Rig r;
  r.bring_online(true);
  CHECK(r.app.screen() == hg::Screen::Ready);
  r.app.on_button(hg::Button::Talk, true);
  CHECK(r.fake.mic_on);
  CHECK(r.app.screen() == hg::Screen::Listening);
  const Value* start = r.fake.last("audio.start");
  CHECK(start != nullptr);
  int stream = start ? static_cast<int>((*start)["stream"].as_int()) : -1;

  std::vector<int16_t> pcm(1600, 1000);  // 100 ms
  for (int i = 0; i < 6; ++i) {
    r.app.on_mic_samples(pcm.data(), pcm.size());
    r.advance(100);
  }
  CHECK(!r.fake.sent_binary.empty());
  hg::proto::BinaryFrame f;
  CHECK(hg::proto::parse_binary(r.fake.sent_binary[0].data(), r.fake.sent_binary[0].size(), f));
  CHECK(f.channel == hg::proto::Channel::Audio);
  CHECK_EQ(int(f.stream), stream);
  size_t samples = 0;
  for (auto& b : r.fake.sent_binary) samples += (b.size() - hg::proto::kBinaryHeader) / 2;
  CHECK_EQ(samples, size_t(9600));

  r.app.on_button(hg::Button::Talk, false);
  CHECK(!r.fake.mic_on);
  CHECK(r.fake.last("audio.end") != nullptr);
  CHECK(r.app.screen() == hg::Screen::Thinking);

  r.server(R"({"type":"turn.start","turn":"a1"})");
  r.server(R"({"type":"status","text":"Searching the web"})");
  CHECK_EQ(r.app.model().detail, std::string("Searching the web"));
  r.server(R"({"type":"reply.delta","turn":"a1","text":"It is"})");
  CHECK(r.app.screen() == hg::Screen::Responding);
  r.server(R"({"type":"reply","turn":"a1","text":"It is sunny."})");
  CHECK_EQ(r.app.model().body, std::string("It is sunny."));
  r.server(R"({"type":"turn.end","turn":"a1","outcome":"success"})");
  r.advance(200);
  CHECK(r.app.screen() == hg::Screen::Ready);
  CHECK_EQ(r.app.model().body, std::string("It is sunny."));
}

TEST("app: a short tap is discarded instead of sent") {
  Rig r;
  r.bring_online(true);
  r.app.on_button(hg::Button::Talk, true);
  r.advance(100);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.fake.last("audio.cancel") != nullptr);
  CHECK(r.fake.last("audio.end") == nullptr);
  CHECK(r.app.screen() == hg::Screen::Ready);
}

TEST("app: buffered microphone data survives a disconnect and a full send queue") {
  auto profile = Rig::profile("ws://hermes.local:8765/gadget");
  profile.recording_alloc = &std::malloc;
  Rig r(profile);
  r.bring_online(true);
  std::vector<int16_t> samples(1280, 1234);
  r.app.on_button(hg::Button::Talk, true);
  r.app.on_mic_samples(samples.data(), 640);
  CHECK_EQ(r.fake.sent_binary.size(), size_t(1));

  r.app.on_network(false);
  CHECK(r.fake.mic_on);
  CHECK(r.app.screen() == hg::Screen::Listening);
  std::fill(samples.begin() + 640, samples.end(), -4321);
  r.app.on_mic_samples(samples.data() + 640, 640);
  r.advance(500);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(!r.fake.mic_on);
  CHECK_EQ(r.fake.count("audio.end"), 0);

  r.fake.sent_binary.clear();
  r.fake.accept_binary = false;
  r.app.on_network(true);
  r.advance(1000);
  r.app.on_transport_open();
  r.server(R"({"type":"welcome","session":"s2","heartbeat_s":20,"paired":true})");
  r.advance(10);
  CHECK_EQ(r.fake.count("audio.start"), 2);
  CHECK_EQ(r.fake.count("audio.end"), 0);
  r.server(R"({"type":"reply","text":"Previous answer"})");
  CHECK(r.app.screen() == hg::Screen::Thinking);

  r.fake.accept_binary = true;
  r.advance(20);
  CHECK_EQ(r.fake.count("audio.end"), 1);
  CHECK_EQ(r.fake.sent_binary.size(), size_t(2));
  for (size_t i = 0; i < r.fake.sent_binary.size(); ++i) {
    const auto& frame = r.fake.sent_binary[i];
    const size_t bytes = 640 * sizeof(int16_t);
    CHECK_EQ(frame.size(), hg::proto::kBinaryHeader + bytes);
    CHECK(std::memcmp(frame.data() + hg::proto::kBinaryHeader, samples.data() + i * 640, bytes) == 0);
  }
}

TEST("app: a buffered recording expires before a late reconnect") {
  auto profile = Rig::profile("ws://hermes.local:8765/gadget");
  profile.recording_alloc = &std::malloc;
  Rig r(profile);
  r.bring_online(true);
  r.app.on_button(hg::Button::Talk, true);
  r.advance(500);
  r.app.on_network(false);
  r.app.on_button(hg::Button::Talk, false);
  r.advance(45010);
  CHECK(r.app.screen() == hg::Screen::Offline);
  r.app.on_network(true);
  r.advance(1000);
  r.app.on_transport_open();
  r.server(R"({"type":"welcome","session":"s2","heartbeat_s":20,"paired":true})");
  r.advance(10);
  CHECK_EQ(r.fake.count("audio.start"), 1);
  CHECK_EQ(r.fake.count("audio.end"), 0);
}

TEST("app: a held recording runs for up to a minute") {
  Rig r;
  r.bring_online(true);
  r.app.on_button(hg::Button::Talk, true);
  for (int i = 0; i < 5; ++i) {
    r.advance(10000);
    r.server(R"({"type":"ping"})");
  }
  CHECK(r.fake.mic_on);
  CHECK(r.fake.last("audio.end") == nullptr);
  r.advance(10100);
  CHECK(!r.fake.mic_on);
  const Value* end = r.fake.last("audio.end");
  CHECK(end != nullptr);
  if (end) CHECK((*end)["duration_ms"].as_int() > 60000);
  CHECK(r.app.screen() == hg::Screen::Thinking);
}

TEST("app: a TALK key that slips mid-recording keeps one recording") {
  hg::DeviceProfile p = Rig::profile("ws://hermes.local:8765/gadget");
  p.talk_release_grace_ms = 400;
  Rig r(p);
  r.bring_online(true);
  r.app.on_button(hg::Button::Talk, true);
  r.advance(1000);
  r.app.on_button(hg::Button::Talk, false);
  r.advance(200);
  CHECK(r.fake.mic_on);  // still recording through the slip
  r.app.on_button(hg::Button::Talk, true);
  r.advance(1000);
  CHECK(r.app.screen() == hg::Screen::Listening);
  r.app.on_button(hg::Button::Talk, false);
  r.advance(300);
  CHECK(r.fake.last("audio.end") == nullptr);
  r.advance(200);
  CHECK(!r.fake.mic_on);
  CHECK_EQ(r.fake.count("audio.start"), 1);
  CHECK_EQ(r.fake.count("audio.end"), 1);
  CHECK(r.app.screen() == hg::Screen::Thinking);

  // A tap is still discarded, measured to the release rather than the end of the grace.
  r.app.on_button(hg::Button::Talk, true);
  r.advance(100);
  r.app.on_button(hg::Button::Talk, false);
  r.advance(500);
  CHECK_EQ(r.fake.count("audio.cancel"), 1);
  CHECK_EQ(r.fake.count("audio.end"), 1);
  CHECK_EQ(r.app.model().hint, std::string("Hold TALK while speaking"));

  // CANCEL while TALK is up throws the recording away; the grace sends nothing.
  r.app.on_button(hg::Button::Talk, true);
  r.advance(1000);
  r.app.on_button(hg::Button::Talk, false);
  r.advance(100);
  r.app.on_button(hg::Button::Cancel, true);
  CHECK(!r.fake.mic_on);
  r.advance(1000);
  r.app.on_button(hg::Button::Cancel, false);
  CHECK_EQ(r.fake.count("audio.cancel"), 2);
  CHECK_EQ(r.fake.count("audio.end"), 1);
}

TEST("app: reply audio plays through the speaker and barge-in stops it") {
  Rig r;
  r.bring_online(true);
  r.server(R"({"type":"audio.start","stream":3,"rate":16000,"format":"pcm16"})");
  CHECK(r.fake.spk_open);
  std::vector<uint8_t> frame(hg::proto::kBinaryHeader + 640, 0);
  hg::proto::write_binary_header(frame.data(), hg::proto::Channel::Audio, 3, 0);
  r.app.on_transport_binary(frame.data(), frame.size());
  CHECK_EQ(r.fake.spk_samples, size_t(320));
  // Frames for another stream are ignored.
  hg::proto::write_binary_header(frame.data(), hg::proto::Channel::Audio, 4, 1);
  r.app.on_transport_binary(frame.data(), frame.size());
  CHECK_EQ(r.fake.spk_samples, size_t(320));
  r.advance(200);
  CHECK(r.app.model().speaking);
  r.app.on_button(hg::Button::Talk, true);
  CHECK(!r.fake.spk_open);
  CHECK(r.app.screen() == hg::Screen::Listening);
}

TEST("app: agent actions run on the device and report results") {
  Rig r;
  int calls = 0;
  hg::Action led;
  led.name = "led.set";
  led.description = "Set the LED colour";
  led.handler = [&](const Value& args, Value& result, std::string& error) {
    ++calls;
    if (args["color"].as_string().empty()) {
      error = "color required";
      return false;
    }
    result.set("color", args["color"]);
    return true;
  };
  r.app.add_action(led);
  r.bring_online(true);
  r.server(R"({"type":"action","id":"x1","name":"led.set","args":{"color":"red"}})");
  const Value* res = r.fake.last("action.result");
  CHECK(res && (*res)["ok"].as_bool() && (*res)["result"]["color"].as_string() == "red");
  r.server(R"({"type":"action","id":"x2","name":"led.set","args":{}})");
  res = r.fake.last("action.result");
  CHECK(res && !(*res)["ok"].as_bool() && (*res)["error"].as_string() == "color required");
  r.server(R"({"type":"action","id":"x3","name":"nope","args":{}})");
  res = r.fake.last("action.result");
  CHECK(res && (*res)["id"].as_string() == "x3" && !(*res)["ok"].as_bool());
  CHECK_EQ(calls, 2);
}

TEST("app: lost connections retry with backoff") {
  Rig r;
  r.bring_online(true);
  r.app.on_transport_closed("server restarted");
  CHECK(r.app.screen() == hg::Screen::Connecting);
  int before = r.fake.connects;
  r.advance(500);
  CHECK_EQ(r.fake.connects, before);
  r.advance(1000);
  CHECK_EQ(r.fake.connects, before + 1);
}

TEST("app: a silent server is detected by the heartbeat timeout") {
  Rig r;
  r.bring_online(true);
  r.advance(61000);
  CHECK(r.fake.closes >= 1);
  CHECK(r.app.screen() == hg::Screen::Connecting);
}

TEST("app: console reconfigures the server and reconnects") {
  Rig r("");
  r.app.begin();
  r.app.on_network(true);
  r.advance(1000);
  CHECK(r.app.screen() == hg::Screen::Error);
  CHECK_EQ(r.app.console("set server ws://10.0.0.5:8765/gadget"), std::string("@ok server"));
  r.advance(100);
  CHECK_EQ(r.fake.url, std::string("ws://10.0.0.5:8765/gadget"));
  CHECK(r.app.console("get token").find("\"value\":\"\"") != std::string::npos);
  r.app.console("set token secret");
  CHECK(r.app.console("get token").find("<set>") != std::string::npos);
  CHECK(r.app.console("status").rfind("@status {", 0) == 0);
}

TEST("app: diag reports the core's state plus what the port adds") {
  Rig r;
  r.bring_online(true);
  CHECK_EQ(r.app.console("diag log"), std::string("@error this device keeps no log"));
  CHECK(r.app.console("help").find("diag") != std::string::npos);

  r.app.on_diag = [](Value& report) { report.set("reset_reason", "brownout"); };
  r.app.recent_log = [] { return std::string("I (10) hg: booted"); };
  std::string out = r.app.console("diag");
  CHECK(out.rfind("@diag {", 0) == 0);
  Value v;
  CHECK(hg::json::parse(out.substr(6), v));
  CHECK_EQ(v["board"].as_string(), std::string("test-board"));
  CHECK_EQ(v["firmware"].as_string(), std::string("1.2.3"));
  CHECK_EQ(v["app"]["phase"].as_string(), std::string("online"));
  CHECK_EQ(v["connection"]["network"].as_string(), std::string("test-wifi"));
  CHECK_EQ(v["reset_reason"].as_string(), std::string("brownout"));
  CHECK_EQ(r.app.console("diag log"), std::string("I (10) hg: booted\n@log end"));

  r.app.on_transport_closed("server went away");
  CHECK(hg::json::parse(r.app.console("diag").substr(6), v));
  CHECK_EQ(v["connection"]["last_close"].as_string(), std::string("server went away"));
}

namespace {

// The server's side of a firmware update, as the hub runs it.
struct OtaServer {
  Rig& r;
  std::vector<uint8_t> image;
  std::string sha;
  uint8_t stream = 9;
  uint16_t seq = 0;

  OtaServer(Rig& rig, size_t size) : r(rig), image(size) {
    for (size_t i = 0; i < size; ++i) image[i] = static_cast<uint8_t>(i * 7);
    hg::crypto::Digest d = hg::crypto::sha256(image.data(), image.size());
    sha = hg::crypto::hex(d.data(), d.size());
  }

  std::string key_b64() const { return r.fake.kv.at("device_key"); }

  std::string offer(size_t size = 0) {
    r.fake.sent.clear();
    r.server(R"({"type":"ota.offer","stream":9,"version":"9.9.9","size":)" +
             std::to_string(size ? size : image.size()) + R"(,"sha256":")" + sha + "\"}");
    const Value* ready = r.fake.last("ota.ready");
    return ready ? (*ready)["nonce"].as_string() : std::string();
  }

  void begin(const std::string& nonce, bool wrong_key = false) {
    std::vector<uint8_t> key;
    hg::crypto::base64_decode(key_b64(), key);
    if (wrong_key) key[0] ^= 1;
    std::string mac = hg::proto::ota_mac(key.data(), key.size(), r.app.device_id(), nonce, sha, image.size());
    r.server(R"({"type":"ota.begin","mac":")" + mac + "\"}");
  }

  void chunk(size_t off, size_t len) {
    std::vector<uint8_t> frame(hg::proto::kBinaryHeader + len);
    hg::proto::write_binary_header(frame.data(), hg::proto::Channel::Firmware, stream, seq++);
    std::copy(image.begin() + static_cast<long>(off), image.begin() + static_cast<long>(off + len),
              frame.begin() + hg::proto::kBinaryHeader);
    r.app.on_transport_binary(frame.data(), frame.size());
  }

  void send_all() {
    for (size_t off = 0; off < image.size(); off += 4096) chunk(off, std::min<size_t>(4096, image.size() - off));
  }

  std::string error_code() const {
    const Value* e = r.fake.last("ota.error");
    return e ? (*e)["code"].as_string() : std::string();
  }
};

}  // namespace

TEST("ota: an authorized image streams in, is checked, and the device restarts into it") {
  FakeUpdater upd;
  Rig r;
  r.hal.updater = &upd;
  r.bring_online(true);
  const Value* hello = r.fake.last("hello");
  CHECK(hello && (*hello)["caps"]["ota"]["max_size"].as_int() == 64 * 1024);

  OtaServer s(r, 40000);
  std::string nonce = s.offer();
  CHECK(!nonce.empty());
  s.begin(nonce);
  const Value* ack = r.fake.last("ota.ack");
  CHECK(ack && (*ack)["offset"].as_int() == 0);
  CHECK(upd.open);
  CHECK_EQ(r.app.screen(), hg::Screen::Updating);
  CHECK(r.app.model().detail.find("9.9.9: 0% of 40 KB") != std::string::npos);

  s.send_all();
  ack = r.fake.last("ota.ack");
  CHECK(ack && (*ack)["offset"].as_int() == 40000);  // 16 KB steps, then the end
  CHECK_EQ(r.app.model().detail, std::string("firmware 9.9.9: 100% of 40 KB"));
  r.server(R"({"type":"ota.end"})");
  const Value* done = r.fake.last("ota.done");
  CHECK(done && (*done)["version"].as_string() == "9.9.9");
  CHECK(upd.installed && upd.image == s.image);
  CHECK(!upd.restarted);  // ota.done leaves first
  r.advance(1100);
  CHECK(upd.restarted);
}

TEST("ota: the device refuses images it can't trust or hold") {
  FakeUpdater upd;
  Rig r;
  r.hal.updater = &upd;
  r.bring_online(true);
  OtaServer s(r, 20000);

  s.begin(s.offer(), /*wrong_key=*/true);
  CHECK_EQ(s.error_code(), std::string("unauthorized"));
  CHECK(!upd.open);

  s.offer(100 * 1024);
  CHECK_EQ(s.error_code(), std::string("too_large"));

  r.server(R"({"type":"ota.begin","mac":"x"})");
  CHECK_EQ(s.error_code(), std::string("no_offer"));

  // A wrong SHA-256: the bytes arrive, but don't match what was offered.
  s.begin(s.offer());
  s.image[5] ^= 0xFF;
  s.send_all();
  r.server(R"({"type":"ota.end"})");
  CHECK_EQ(s.error_code(), std::string("checksum"));
  CHECK(!upd.installed);

  // The port rejects the image itself.
  s.image[5] ^= 0xFF;
  s.seq = 0;
  upd.reject_image = true;
  s.begin(s.offer());
  s.send_all();
  r.server(R"({"type":"ota.end"})");
  CHECK_EQ(s.error_code(), std::string("invalid"));
  CHECK(r.fake.last("ota.done") == nullptr);
  CHECK(r.app.model().detail.find("Update failed: not an app image") != std::string::npos);
}

TEST("ota: a missing chunk, a stall or a dropped connection abandons the update") {
  FakeUpdater upd;
  Rig r;
  r.hal.updater = &upd;
  r.bring_online(true);
  OtaServer s(r, 20000);

  s.begin(s.offer());
  s.chunk(0, 4096);
  ++s.seq;  // skip one
  s.chunk(8192, 4096);
  CHECK_EQ(s.error_code(), std::string("sequence"));
  CHECK(!upd.open);
  CHECK(r.app.screen() != hg::Screen::Updating);

  s.seq = 0;
  s.begin(s.offer());
  s.chunk(0, 4096);
  r.advance(31000);
  CHECK_EQ(s.error_code(), std::string("timeout"));
  CHECK(!upd.open);

  s.seq = 0;
  s.begin(s.offer());
  s.chunk(0, 4096);
  r.app.on_transport_closed("gone");
  CHECK(!upd.open);
  CHECK(r.app.status_json().find("\"update\"") == std::string::npos);

  // Devices without an update slot don't advertise one, and say so if offered an image.
  Rig plain;
  plain.bring_online(true);
  const Value* hello = plain.fake.last("hello");
  CHECK(hello && !(*hello)["caps"]["ota"].is_object());
  OtaServer p(plain, 100);
  p.offer();
  CHECK_EQ(p.error_code(), std::string("unsupported"));
}

TEST("ota: a newly installed firmware is kept once it reaches Hermes") {
  FakeUpdater upd;
  upd.pending = true;
  Rig r;
  r.hal.updater = &upd;
  r.app.begin();
  r.app.on_network(true, "test-wifi");
  r.advance(1000);
  r.app.on_transport_open();
  r.server(R"({"type":"challenge","nonce":"bm9uY2U=","enrolled":false})");
  CHECK(!upd.confirmed);  // authenticating isn't enough
  r.server(R"({"type":"welcome","session":"s1","heartbeat_s":20,"paired":false})");
  CHECK(upd.confirmed);
}

TEST("app: sensor readings are reported, rate limited") {
  Rig r;
  r.bring_online(true);
  r.fake.sent.clear();
  r.app.set_sensor("battery_pct", 80);
  r.advance(100);
  const Value* st = r.fake.last("state");
  CHECK(st && (*st)["sensors"]["battery_pct"].as_number() == 80);
  r.fake.sent.clear();
  r.app.set_sensor("battery_pct", 79);
  r.advance(100);
  CHECK(r.fake.last("state") == nullptr);
  r.advance(2100);
  CHECK(r.fake.last("state") != nullptr);
}

TEST("app: the mascot fills idle, listening and thinking screens") {
  Rig r;
  r.bring_online(true);
  CHECK(r.app.model().hero);  // idle
  r.app.on_button(hg::Button::Talk, true);
  CHECK(r.app.screen() == hg::Screen::Listening && r.app.model().hero);
  r.advance(500);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.app.screen() == hg::Screen::Thinking && r.app.model().hero);
  // Audio before text: the mascot speaks; text arrives: the reply takes the screen.
  r.server(R"({"type":"audio.start","stream":2,"rate":16000,"format":"pcm16"})");
  CHECK(r.app.screen() == hg::Screen::Responding && r.app.model().hero);
  r.server(R"({"type":"reply","text":"Done."})");
  CHECK(!r.app.model().hero);
}

TEST("app: a finished reply stays readable, then the mascot returns; UP brings it back") {
  Rig r;
  r.bring_online(true);
  r.server(R"({"type":"turn.start","turn":"t"})");
  r.server(R"({"type":"reply","turn":"t","text":"Here is the answer."})");
  r.server(R"({"type":"turn.end","turn":"t","outcome":"success"})");
  r.advance(200);
  CHECK(r.app.screen() == hg::Screen::Ready);
  CHECK(!r.app.model().hero);
  CHECK_EQ(r.app.model().body, std::string("Here is the answer."));
  r.advance(21000);
  CHECK(r.app.model().hero);
  r.app.on_button(hg::Button::Up, true);
  CHECK(!r.app.model().hero);
  CHECK_EQ(r.app.model().body, std::string("Here is the answer."));
}

TEST("touch: pause keeps the reply readable; page buttons move without recording") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  std::string text;
  for (int i = 0; i < 40; ++i) text += "sentence " + std::to_string(i) + " of a long answer. ";
  r.server(R"({"type":"turn.start","turn":"t"})");
  r.server(R"({"type":"reply","turn":"t","text":")" + text + "\"}");
  r.server(R"({"type":"turn.end","turn":"t","outcome":"success"})");
  r.advance(200);
  hg::TouchGestures touch(r.app);
  auto tap = [&](int x) {
    touch.update(true, x, 220, r.fake.clock);
    touch.update(false, 0, 0, r.fake.clock);
  };
  tap(160);  // pause text
  r.advance(25000);
  CHECK(!r.app.model().hero);
  CHECK_EQ(r.app.model().scroll, 0);
  CHECK_EQ(r.app.model().body, text);
  CHECK_EQ(r.fake.count("audio.start"), 0);
  tap(280);  // next page
  CHECK(r.app.model().scroll > 1);
  const int page = r.app.model().scroll;
  r.server(R"({"type":"ping","ts":1})");
  r.advance(25000);
  CHECK_EQ(r.app.model().scroll, page);
  CHECK(!r.app.model().hero);
  tap(40);  // previous page
  CHECK_EQ(r.app.model().scroll, 0);
  tap(160);  // resume automatic paging
  r.advance(8100);
  CHECK(r.app.model().scroll > 0);
  CHECK_EQ(r.fake.count("audio.start"), 0);
}

TEST("touch: last reply opens paused without replaying audio or sending a request") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.server(R"({"type":"turn.start","turn":"t"})");
  r.server(R"({"type":"reply","turn":"t","text":"Here is the answer."})");
  r.server(R"({"type":"turn.end","turn":"t","outcome":"success"})");
  r.advance(21000);
  CHECK(r.app.model().hero);
  const size_t messages = r.fake.sent.size();
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.model().hero);
  CHECK_EQ(r.app.model().body, std::string("Here is the answer."));
  r.advance(25000);
  CHECK(!r.app.model().hero);
  CHECK_EQ(r.fake.sent.size(), messages);
  CHECK(!r.fake.spk_open);
}

TEST("touch: reading holds do not talk in tap mode; dragging off does not change pages") {
  Rig r(Rig::touch_profile());
  r.fake.kv["talk_mode"] = "tap";
  r.bring_online(true);
  r.server(R"({"type":"reply","text":"Here is the answer."})");
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 220, r.fake.clock);
  r.advance(1500);
  touch.tick(r.fake.clock);
  CHECK(!r.fake.mic_on);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.model().reading == hg::Reading::Paused);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(true, 280, 220, r.fake.clock + 50);
  touch.update(false, 0, 0, r.fake.clock + 60);
  CHECK(r.app.model().reading == hg::Reading::Paused);
  CHECK_EQ(r.app.model().scroll, 0);
  CHECK_EQ(r.fake.count("audio.start"), 0);
  // The text area still starts hands-free speech with a tap.
  touch.update(true, 160, 100, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.fake.mic_on);
  CHECK(r.app.screen() == hg::Screen::Listening);
  CHECK(r.app.model().reading == hg::Reading::None);
}

TEST("touch: pausing text keeps audio playing; a pending reading touch never answers a new prompt") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.server(R"({"type":"audio.start","stream":2,"rate":16000,"format":"pcm16"})");
  r.server(R"({"type":"reply","text":"Here is the answer."})");
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  r.advance(25000);
  CHECK(r.fake.spk_open);
  CHECK(r.app.model().speaking);
  CHECK(r.app.model().reading == hg::Reading::Paused);
  touch.update(true, 160, 220, r.fake.clock);
  r.server(R"({"type":"prompt","id":"q1","title":"Confirm","text":"Continue?"})");
  r.advance(1000);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK(r.app.model().reading == hg::Reading::None);
  CHECK(r.fake.last("prompt.reply") == nullptr);
  CHECK_EQ(r.fake.count("audio.start"), 0);
}

TEST("touch: cancel leaves paused text; each new reply starts with automatic pages") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.server(R"({"type":"reply","text":"Here is the answer."})");
  r.server(R"({"type":"turn.end","outcome":"success"})");
  r.advance(200);
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.model().reading == hg::Reading::Paused);
  touch.update(true, 160, 100, r.fake.clock);
  touch.update(true, 160, 180, r.fake.clock + 50);
  touch.update(false, 0, 0, r.fake.clock + 60);
  CHECK(r.app.model().hero);
  CHECK(r.app.model().reading == hg::Reading::Recall);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.model().reading == hg::Reading::Paused);
  r.app.submit_text("Next question");
  CHECK(r.app.model().reading == hg::Reading::None);
  r.server(R"({"type":"turn.start","turn":"next"})");
  r.server(R"({"type":"reply.delta","turn":"next","text":"An unfinished"})");
  CHECK(r.app.model().reading == hg::Reading::None);
  r.server(R"({"type":"reply","turn":"next","text":"A new answer."})");
  CHECK(r.app.model().reading == hg::Reading::Auto);
}

TEST("touch: screen timeout preserves paused text and the first touch only wakes it") {
  Rig r(Rig::touch_profile());
  r.fake.backlight = true;
  r.fake.kv["screen_timeout"] = "30";
  r.bring_online(true);
  r.server(R"({"type":"reply","text":"Here is the answer."})");
  r.server(R"({"type":"turn.end","outcome":"success"})");
  r.advance(200);
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  r.advance(31000);
  CHECK(r.fake.asleep);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.fake.asleep);
  CHECK(r.app.model().reading == hg::Reading::Paused);
  CHECK_EQ(r.app.model().body, std::string("Here is the answer."));
  CHECK_EQ(r.fake.count("audio.start"), 0);
  touch.update(true, 160, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.model().reading == hg::Reading::Auto);
}

TEST("touch: reading controls use panel coordinates on round and rounded screens") {
  for (bool round : {true, false}) {
    Rig r(Rig::touch_profile());
    if (round) r.fake.make_round(466);
    else {
      r.fake.width = 368;
      r.fake.height = 448;
      r.fake.corner_radius = 40;
      r.fake.fb.assign(368 * 448, 0);
    }
    r.bring_online(true);
    r.server(R"({"type":"reply","text":"Read this answer at your own pace."})");
    const int x = round ? 233 : 184, y = round ? 377 : 428;
    hg::TouchGestures touch(r.app);
    touch.update(true, x, y, r.fake.clock);
    touch.update(false, 0, 0, r.fake.clock);
    CHECK(r.app.model().reading == hg::Reading::Paused);
    CHECK_EQ(r.fake.count("audio.start"), 0);
    CHECK(r.app.reading_control_hit(0, 0) == hg::ReadingControl::None);
    CHECK(r.app.reading_control_hit(x, y - 50) == hg::ReadingControl::None);
  }
  Rig buttons;
  buttons.bring_online(true);
  buttons.server(R"({"type":"reply","text":"Button controls are unchanged."})");
  CHECK(buttons.app.model().reading == hg::Reading::None);
  CHECK(buttons.app.reading_control_hit(160, 220) == hg::ReadingControl::None);
}

TEST("app: hero animation redraws only a slice of the screen") {
  Rig r;
  r.bring_online(true);
  r.advance(200);
  int flushes = r.fake.flushes, rows = r.fake.flushed_rows;
  r.advance(6000);  // at least one blink cycle, nothing else changing
  flushes = r.fake.flushes - flushes;
  rows = r.fake.flushed_rows - rows;
  CHECK(flushes > 0);
  // Each blink flushes only the eye rows (~25 of the 196-row mascot area).
  CHECK(rows / flushes < 60);
}

TEST("app: holding CANCEL starts a new session; a short press still cancels") {
  Rig r;
  r.bring_online(true);
  r.server(R"({"type":"turn.start","turn":"t1"})");
  CHECK(r.app.screen() == hg::Screen::Thinking);
  r.app.on_button(hg::Button::Cancel, true);
  r.advance(200);
  r.app.on_button(hg::Button::Cancel, false);
  CHECK(r.fake.last("cancel") != nullptr);
  CHECK(r.fake.last("session.new") == nullptr);

  r.fake.sent.clear();
  r.app.on_button(hg::Button::Cancel, true);
  r.advance(1000);
  CHECK(r.app.model().hint.find("New session in") == 0);  // countdown while holding
  CHECK(r.fake.last("session.new") == nullptr);
  r.advance(1200);
  CHECK(r.fake.last("session.new") != nullptr);  // fires without waiting for release
  CHECK(r.app.screen() == hg::Screen::Thinking);
  r.app.on_button(hg::Button::Cancel, false);
  CHECK(r.fake.last("cancel") == nullptr);  // the release does not also cancel
}

TEST("app: a new session discards a recording in progress") {
  Rig r;
  r.bring_online(true);
  r.app.on_button(hg::Button::Talk, true);
  CHECK(r.fake.mic_on);
  CHECK(r.app.console("new-session") == "@ok new-session");
  CHECK(!r.fake.mic_on);
  CHECK(r.fake.last("audio.cancel") != nullptr);
  CHECK(r.fake.last("session.new") != nullptr);
}

TEST("app: rendering is deterministic for the same model") {
  Rig a, b;
  a.bring_online(true);
  b.bring_online(true);
  a.server(R"({"type":"reply","text":"Hello from Hermes"})");
  b.server(R"({"type":"reply","text":"Hello from Hermes"})");
  a.advance(300);
  b.advance(300);
  CHECK(a.fake.fb == b.fake.fb);
  CHECK(a.fake.flushes > 0);
}

TEST("app: a question from Hermes shows the mascot with TALK/CANCEL answers") {
  Rig r;
  r.bring_online(true);
  r.server(R"({"type":"turn.start","turn":"t"})");
  r.server(R"({"type":"prompt","id":"q1","title":"Confirm /new","text":"This starts a fresh session."})");
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK(r.app.model().hero);
  CHECK_EQ(r.app.model().headline, std::string("Confirm /new"));
  CHECK_EQ(r.app.model().yes, std::string("TALK: Yes"));
  CHECK_EQ(r.app.model().no, std::string("CANCEL: No"));
  // A press that lands as the question appears was meant for something else.
  r.app.on_button(hg::Button::Talk, true);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.fake.last("prompt.reply") == nullptr);
  CHECK(r.app.screen() == hg::Screen::Prompt);
  r.advance(700);
  r.app.on_button(hg::Button::Talk, true);
  const Value* reply = r.fake.last("prompt.reply");
  CHECK(reply != nullptr);
  if (!reply) return;
  CHECK_EQ((*reply)["id"].as_string(), std::string("q1"));
  CHECK_EQ((*reply)["answer"].as_string(), std::string("yes"));
  CHECK(!r.fake.mic_on);  // answering does not start a recording
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.app.screen() == hg::Screen::Thinking);
}

TEST("app: CANCEL answers no and holding it does not start a new session") {
  Rig r;
  r.bring_online(true);
  r.server(R"({"type":"prompt","id":"q2","title":"Allow command?","text":"rm -rf build"})");
  r.advance(700);
  r.app.on_button(hg::Button::Cancel, true);
  r.advance(2500);
  CHECK(r.fake.last("session.new") == nullptr);
  r.app.on_button(hg::Button::Cancel, false);
  const Value* reply = r.fake.last("prompt.reply");
  CHECK(reply && (*reply)["answer"].as_string() == "no");
  CHECK(r.app.screen() == hg::Screen::Ready);
}

TEST("app: a question waits for a recording, and can be withdrawn or expire") {
  Rig r;
  r.bring_online(true);
  r.app.on_button(hg::Button::Talk, true);
  r.server(R"({"type":"prompt","id":"q3","text":"Continue?"})");
  CHECK(r.app.screen() == hg::Screen::Listening);
  r.advance(500);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.fake.last("audio.end") != nullptr);
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK(r.app.status_json().find("\"prompt\":\"q3\"") != std::string::npos);

  r.server(R"({"type":"prompt.close","id":"other"})");
  CHECK(r.app.screen() == hg::Screen::Prompt);
  r.server(R"({"type":"prompt.close","id":"q3"})");
  CHECK(r.app.screen() != hg::Screen::Prompt);

  r.server(R"({"type":"prompt","id":"q4","text":"Quick?","ttl_s":5})");
  CHECK(r.app.screen() == hg::Screen::Prompt);
  r.advance(5100);
  CHECK(r.app.screen() != hg::Screen::Prompt);
  CHECK(r.fake.last("prompt.reply") == nullptr);  // expiry is silent; Hermes times out on its own

  r.server(R"({"type":"prompt","id":"q5","text":"Via console?"})");
  CHECK(r.app.console("yes") == "@ok yes");
  CHECK(r.fake.last("prompt.reply") && (*r.fake.last("prompt.reply"))["id"].as_string() == "q5");
  CHECK(r.app.console("no") == "@error no question to answer");
}

TEST("app: connection, pairing and setup screens show the mascot") {
  Rig r;
  r.app.begin();
  r.app.on_network(true, "wifi");
  r.advance(1000);
  CHECK(r.app.screen() == hg::Screen::Connecting && r.app.model().hero);
  r.app.on_transport_open();
  r.server(R"({"type":"challenge","nonce":"bm9uY2U=","enrolled":false})");
  r.server(R"({"type":"welcome","session":"s1","heartbeat_s":20,"paired":false})");
  CHECK(r.app.screen() == hg::Screen::Pairing && r.app.model().hero);
  r.server(R"({"type":"pairing","code":"ABCD2345","command":"hermes pairing approve gadget ABCD2345"})");
  CHECK(r.app.model().headline.find("ABCD2345") != std::string::npos);
  CHECK(r.app.model().detail.find("hermes pairing approve gadget ABCD2345") != std::string::npos);
  CHECK(r.app.model().caption_lines >= 3);

  Rig unset("");
  unset.app.begin();
  unset.app.on_network(true);
  unset.advance(1000);
  CHECK(unset.app.screen() == hg::Screen::Error && unset.app.model().hero);
}

TEST("app: short cards sit under the mascot, long ones use the text layout") {
  Rig r;
  r.bring_online(true);
  r.server(R"({"type":"display","title":"Timer","body":"Pasta: 9 min"})");
  CHECK(r.app.screen() == hg::Screen::Card && r.app.model().hero);
  CHECK_EQ(r.app.model().detail, std::string("Pasta: 9 min"));
  std::string body;
  for (int i = 0; i < 30; ++i) body += "line " + std::to_string(i) + " of a long card. ";
  r.server(R"({"type":"display","title":"Notes","ttl_s":0,"body":")" + body + "\"}");
  CHECK(r.app.screen() == hg::Screen::Card && !r.app.model().hero);
  CHECK_EQ(r.app.model().scroll, 0);
  r.advance(8100);
  CHECK(r.app.model().scroll > 0);  // pages without scroll buttons
}

TEST("app: long replies page themselves; UP/DOWN pauses the paging") {
  Rig r;
  r.bring_online(true);
  std::string text;
  for (int i = 0; i < 40; ++i) text += "sentence " + std::to_string(i) + " of a long answer. ";
  r.server(R"({"type":"turn.start","turn":"t"})");
  r.server(R"({"type":"reply","turn":"t","text":")" + text + "\"}");
  r.server(R"({"type":"turn.end","turn":"t","outcome":"success"})");
  CHECK_EQ(r.app.model().scroll, 0);
  r.advance(4000);
  CHECK_EQ(r.app.model().scroll, 0);  // the first page gets its reading time
  r.advance(4100);
  int page2 = r.app.model().scroll;
  CHECK(page2 > 0);
  r.advance(8100);
  CHECK(r.app.model().scroll > page2);

  r.server(R"({"type":"ping","ts":1})");  // keep the heartbeat alive through the long waits
  int before = r.app.model().scroll;
  r.app.on_button(hg::Button::Up, true);
  int manual = r.app.model().scroll;
  CHECK(manual < before);
  r.advance(12000);
  CHECK_EQ(r.app.model().scroll, manual);  // paused after a manual scroll
  CHECK(!r.app.model().hero);              // and the reply is still on screen

  // Paging stops at the last page, which stays readable before the mascot returns.
  int last = -1;
  for (int i = 0; i < 40 && r.app.model().scroll != last; ++i) {
    last = r.app.model().scroll;
    r.server(R"({"type":"ping","ts":1})");
    r.advance(9000);
  }
  CHECK(!r.app.model().hero);
  r.advance(25000);
  CHECK(r.app.model().hero);
}

TEST("app: on a round panel everything stays inside the circle") {
  Rig r;
  r.fake.make_round(466);
  r.bring_online(true);
  const Value* hello = r.fake.last("hello");
  CHECK(hello && (*hello)["caps"]["display"]["shape"].as_string() == "round");
  r.server(R"({"type":"reply","text":"A long enough answer to fill several lines of the round screen with text."})");
  r.advance(300);
  CHECK(r.app.model().body.size() > 0);
  // Every pixel outside the circle is still the background colour.
  const uint16_t bg = r.fake.fb[static_cast<size_t>(233 * 466)];  // left edge of the middle row
  int stray = 0, drawn = 0;
  for (int y = 0; y < 466; ++y) {
    for (int x = 0; x < 466; ++x) {
      int dx = 2 * x + 1 - 466, dy = 2 * y + 1 - 466;
      bool lit = r.fake.fb[static_cast<size_t>(y * 466 + x)] != bg;
      if (dx * dx + dy * dy > 466 * 466) stray += lit;
      else drawn += lit;
    }
  }
  CHECK_EQ(stray, 0);
  CHECK(drawn > 1000);  // and the reply really was drawn inside
}

TEST("touch: hold to talk, lift to send") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  CHECK_EQ(r.app.model().hint, std::string("Hold the screen to talk"));
  hg::TouchGestures touch(r.app);
  touch.update(true, 200, 200, r.fake.clock);
  CHECK(!r.fake.mic_on);  // not yet: it could still become a swipe
  r.advance(150);
  touch.tick(r.fake.clock);
  CHECK(r.fake.mic_on);
  CHECK_EQ(r.app.model().detail, std::string("Lift your finger to send"));
  r.advance(600);
  touch.update(true, 204, 203, r.fake.clock);  // a wobbly finger is still a hold
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.fake.mic_on);
  CHECK(r.fake.last("audio.end") != nullptr);
}

TEST("touch: swipe down while holding discards the recording") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  hg::TouchGestures touch(r.app);
  touch.update(true, 200, 150, r.fake.clock);
  r.advance(500);
  touch.tick(r.fake.clock);
  CHECK(r.fake.mic_on);
  touch.update(true, 205, 260, r.fake.clock);
  CHECK(!r.fake.mic_on);
  CHECK(r.fake.last("audio.cancel") != nullptr);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.fake.last("audio.end") == nullptr);
}

TEST("touch: tap answers yes, swipe answers no, sideways drags do nothing") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  hg::TouchGestures touch(r.app);
  r.server(R"({"type":"prompt","id":"q1","title":"Allow?","text":"rm -rf build"})");
  CHECK_EQ(r.app.model().yes, std::string("Tap: Yes"));
  CHECK_EQ(r.app.model().no, std::string("Swipe: No"));
  r.advance(700);
  touch.update(true, 100, 100, r.fake.clock);  // sideways: ignored
  touch.update(true, 200, 104, r.fake.clock);
  r.advance(300);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.fake.last("prompt.reply") == nullptr);
  CHECK(!r.fake.mic_on);

  touch.update(true, 200, 200, r.fake.clock);  // quick tap
  r.advance(40);
  touch.update(false, 0, 0, r.fake.clock);
  const Value* yes = r.fake.last("prompt.reply");
  CHECK(yes && (*yes)["answer"].as_string() == "yes");

  r.server(R"({"type":"prompt","id":"q2","title":"Allow?","text":"git push --force"})");
  r.advance(700);
  touch.update(true, 200, 120, r.fake.clock);
  r.advance(30);
  touch.update(true, 202, 220, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  const Value* no = r.fake.last("prompt.reply");
  CHECK(no && (*no)["id"].as_string() == "q2" && (*no)["answer"].as_string() == "no");
}

TEST("touch: swipes can be turned off; board settings go through the console") {
  Rig r(Rig::touch_profile());
  std::string changed;
  r.app.on_setting_changed = [&](std::string_view key) { changed = std::string(key); };
  r.bring_online(true);
  CHECK_EQ(r.app.console("set touch_cancel pwr"), std::string("@ok touch_cancel"));
  CHECK_EQ(changed, std::string("touch_cancel"));
  CHECK(r.app.console("get touch_cancel").find("\"pwr\"") != std::string::npos);
  CHECK(r.app.console("help").find("touch_cancel") != std::string::npos);
  CHECK_EQ(r.app.console("set nonsense 1"), std::string("@error unknown key"));

  hg::TouchGestures touch(r.app);
  touch.set_swipe_cancel(false);
  r.server(R"({"type":"turn.start","turn":"t"})");
  touch.update(true, 200, 100, r.fake.clock);
  touch.update(true, 200, 260, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.fake.last("cancel") == nullptr);
}

TEST("settings: physical chord opens locally and saves volume, brightness and talk mode") {
  Rig r;
  r.fake.backlight = true;
  r.app.begin();
  r.app.on_button(hg::Button::Cancel, true);
  r.app.on_button(hg::Button::Talk, true);
  r.advance(1000);
  CHECK(r.app.screen() == hg::Screen::Settings);
  r.app.on_button(hg::Button::Talk, false);
  r.app.on_button(hg::Button::Cancel, false);
  CHECK_EQ(r.app.model().detail, std::string("Speaker volume"));
  r.app.on_button(hg::Button::Talk, true);
  r.app.on_button(hg::Button::Talk, false);
  CHECK_EQ(r.fake.volume, 80);
  CHECK_EQ(r.fake.kv["volume"], std::string("80"));
  r.app.console("cancel");
  r.app.console("talk");
  r.app.console("release");
  CHECK_EQ(r.fake.brightness, 10);
  CHECK_EQ(r.fake.kv["brightness"], std::string("10"));
  r.app.console("cancel");
  r.app.console("talk");
  r.app.console("release");
  CHECK_EQ(r.fake.kv["talk_mode"], std::string("tap"));
  r.app.on_button(hg::Button::Talk, true);
  r.app.on_button(hg::Button::Cancel, true);
  r.advance(1000);
  r.app.on_button(hg::Button::Cancel, false);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(!r.app.settings_open());
  CHECK_EQ(r.fake.kv["talk_mode"], std::string("tap"));
  Rig reboot;
  reboot.fake.backlight = true;
  reboot.fake.kv = r.fake.kv;
  reboot.app.begin();
  CHECK_EQ(reboot.fake.volume, 80);
  CHECK_EQ(reboot.fake.brightness, 10);
  CHECK_EQ(reboot.app.device_id(), r.app.device_id());
}

TEST("voice: the selected silence interval keeps a natural pause inside the same recording") {
  Rig r;
  r.fake.kv["talk_mode"] = "tap";
  r.fake.kv["end_silence_ms"] = "1500";
  r.bring_online(true);
  r.app.console("talk");
  r.app.console("release");
  std::vector<int16_t> speech(320, 4000), quiet(320, 0);
  for (int i = 0; i < 20; ++i) { r.app.on_mic_samples(speech.data(), speech.size()); r.advance(20); }
  for (int i = 0; i < 50; ++i) { r.app.on_mic_samples(quiet.data(), quiet.size()); r.advance(20); }
  CHECK(r.fake.mic_on);
  CHECK(r.fake.last("audio.end") == nullptr);
  for (int i = 0; i < 30; ++i) { r.app.on_mic_samples(quiet.data(), quiet.size()); r.advance(20); }
  CHECK(!r.fake.mic_on);
  CHECK(r.fake.last("audio.end") != nullptr);
  CHECK_EQ(r.fake.count("audio.start"), 1);
}

TEST("voice: recording cues drain locally before microphone samples leave the device") {
  Rig r;
  r.fake.kv["recording_cues"] = "1";
  r.fake.spk_drains = true;
  r.bring_online(true);
  r.app.console("talk");
  CHECK(r.fake.spk_samples > 0);
  std::vector<int16_t> speech(320, 4000);
  r.app.on_mic_samples(speech.data(), speech.size());
  CHECK(r.fake.sent_binary.empty());
  r.advance(100);
  r.app.on_mic_samples(speech.data(), speech.size());
  CHECK(r.fake.sent_binary.empty());
  r.fake.spk_open = false;  // physical audio driver reports the tone has drained
  r.advance(10);
  r.app.on_mic_samples(speech.data(), speech.size());
  CHECK_EQ(r.fake.sent_binary.size(), size_t(1));
  r.advance(400);
  const size_t start_tone = r.fake.spk_samples;
  r.app.console("release");
  CHECK(!r.fake.mic_on);
  CHECK(r.fake.last("audio.end") != nullptr);
  CHECK(r.fake.spk_samples > start_tone);  // end tone is local too
  r.app.console("set mute 1");
  const size_t before = r.fake.spk_samples;
  r.app.console("talk");
  r.advance(400);
  r.app.console("release");
  CHECK_EQ(r.fake.spk_samples, before);
}

TEST("settings: voice, text and language settings persist and reject invalid input") {
  Rig r;
  r.app.begin();
  for (const char* line : {"set end_silence_ms 2400", "set recording_cues 1", "set text_size large", "set language es"})
    CHECK(r.app.console(line).rfind("@ok", 0) == 0);
  const auto saved = r.fake.kv;
  for (const char* line : {"set end_silence_ms -1", "set end_silence_ms 10ms", "set end_silence_ms 3001",
                          "set recording_cues yes", "set text_size huge", "set language xx"})
    CHECK(r.app.console(line).rfind("@error", 0) == 0);
  CHECK_EQ(r.fake.kv, saved);
  Rig reboot;
  reboot.fake.kv = saved;
  reboot.app.begin();
  CHECK(reboot.app.model().language == hg::Language::Spanish);
  CHECK(reboot.app.model().large_text);
  CHECK(reboot.app.open_settings());
  CHECK_EQ(reboot.app.model().headline, std::string("Ajustes"));
  CHECK_EQ(reboot.app.model().detail, std::string("Volumen del altavoz"));
  reboot.app.close_settings();
  reboot.app.console("set language en");
  CHECK(reboot.app.open_settings());
  CHECK_EQ(reboot.app.model().headline, std::string("Settings"));
}

TEST("voice: a stalled or cancelled start cue cannot block recording") {
  Rig r;
  r.fake.kv["recording_cues"] = "1";
  r.fake.spk_drains = true;
  r.bring_online(true);
  r.app.console("talk");
  r.advance(500);
  CHECK(!r.fake.spk_open);
  const int16_t speech[] = {4000, -4000};
  r.app.on_mic_samples(speech, 2);
  CHECK_EQ(r.fake.sent_binary.size(), size_t(1));
  r.app.console("cancel");
  r.app.console("release");
  r.app.console("talk");
  CHECK(r.fake.spk_open);
  r.app.console("cancel");
  CHECK(!r.fake.spk_open);
  CHECK(!r.fake.mic_on);
  CHECK_EQ(r.fake.count("audio.end"), 0);
}

TEST("touch: quick controls change volume and text while preserving the spoken reply") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.server(R"({"type":"audio.start","stream":2,"rate":16000,"format":"pcm16"})");
  const std::string answer = "Una canción para el niño y el pingüino. ¿Quieres oír más?";
  r.server(R"({"type":"reply","text":")" + answer + "\"}");
  hg::TouchGestures touch(r.app);
  auto tap = [&](int x, int y) {
    touch.update(true, x, y, r.fake.clock);
    touch.update(false, 0, 0, r.fake.clock);
  };
  tap(100, 4);  // title opens controls without stopping playback
  CHECK(r.app.quick_controls_open());
  CHECK(r.fake.spk_open);
  CHECK(r.fake.last("cancel") == nullptr);
  tap(260, 95);  // volume up
  CHECK_EQ(r.fake.volume, 80);
  CHECK_EQ(r.fake.kv["volume"], std::string("80"));
  tap(230, 165);  // large text
  CHECK(r.app.model().large_text);
  CHECK_EQ(r.fake.kv["text_size"], std::string("large"));
  tap(160, 220);  // done
  CHECK(!r.app.quick_controls_open());
  CHECK(r.fake.spk_open);
  CHECK_EQ(r.app.model().body, answer);
  CHECK_EQ(r.fake.count("audio.start"), 0);
  r.app.on_button(hg::Button::Cancel, true);
  CHECK(r.app.open_quick_controls());
  r.advance(2200);
  CHECK(r.app.quick_controls_open());
  CHECK_EQ(r.fake.count("session.new"), 0);
  touch.update(true, 230, 165, r.fake.clock);
  r.server(R"({"type":"prompt","id":"q","title":"Confirm","text":"Continue?"})");
  touch.update(false, 0, 0, r.fake.clock);  // an old touch must not answer the new prompt
  CHECK(!r.app.quick_controls_open());
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK_EQ(r.fake.count("prompt.reply"), 0);
}

TEST("touch: text controls work without a speaker and never start a recording") {
  Rig r(Rig::touch_profile());
  r.hal.speaker = nullptr;
  r.bring_online(true);
  CHECK(r.app.open_quick_controls());
  CHECK(r.app.quick_control_hit(160, 95) == hg::QuickControl::None);
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 95, r.fake.clock);
  r.advance(1200);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.fake.mic_on);
  CHECK_EQ(r.fake.count("audio.start"), 0);
  touch.update(true, 230, 165, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.model().large_text);
  r.app.console("cancel");
  CHECK(!r.app.quick_controls_open());
  CHECK_EQ(r.fake.count("cancel"), 0);
}

TEST("ui: round quick controls use panel coordinates and preserve hit areas at large text") {
  FakeHal display;
  display.make_round(466);
  hg::Ui ui(display, true);
  hg::UiModel m;
  m.screen = hg::Screen::Controls;
  m.speaker_button = true;
  m.language = hg::Language::Spanish;
  ui.render(m);
  CHECK(ui.control_hit(m, 125, 200) == hg::QuickControl::VolumeDown);
  CHECK(ui.control_hit(m, 233, 200) == hg::QuickControl::Mute);
  CHECK(ui.control_hit(m, 340, 200) == hg::QuickControl::VolumeUp);
  CHECK(ui.control_hit(m, 150, 300) == hg::QuickControl::TextNormal);
  CHECK(ui.control_hit(m, 310, 300) == hg::QuickControl::TextLarge);
  ui.set_large_text(true);
  CHECK(ui.control_hit(m, 310, 300) == hg::QuickControl::TextLarge);
  CHECK(ui.control_hit(m, 233, 377) == hg::QuickControl::Close);
  CHECK(ui.control_hit(m, 20, 300) == hg::QuickControl::None);
}

TEST("ui: larger text wraps fewer characters while keeping header and touch controls fixed") {
  FakeHal display;
  hg::Ui ui(display, true);
  const auto normal = ui.layout();
  ui.set_large_text(true);
  CHECK(ui.layout().body_cols < normal.body_cols);
  CHECK(ui.layout().body_rows < normal.body_rows);
  CHECK_EQ(ui.layout().scale, normal.scale);
  CHECK_EQ(ui.layout().header_h, normal.header_h);
  CHECK_EQ(ui.layout().bottom_h, normal.bottom_h);
  hg::UiModel m;
  m.screen = hg::Screen::Ready;
  m.body = "El niño canta una canción. ";
  m.reading = hg::Reading::Paused;
  m.language = hg::Language::Spanish;
  ui.render(m);
  CHECK(ui.reading_hit(m, 160, 220) == hg::ReadingControl::TogglePause);
}

TEST("settings: hardware checks are local and prompts release the microphone") {
  Rig r;
  r.bring_online(true);
  CHECK(r.app.open_settings());
  for (int i = 0; i < 3; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Microphone check"));
  r.app.console("talk");
  r.app.console("release");
  CHECK(r.fake.mic_on);
  const int16_t samples[] = {32767, -32767, 32767, -32767};
  r.app.on_mic_samples(samples, 4);
  CHECK_EQ(r.app.model().level, uint8_t(99));
  CHECK(r.app.model().body.find("Local only") != std::string::npos);
  CHECK(r.fake.sent_binary.empty());
  CHECK(r.fake.last("audio.start") == nullptr);
  r.app.console("cancel");
  CHECK(!r.fake.mic_on);
  CHECK_EQ(r.app.model().detail, std::string("Speaker check"));
  r.app.console("talk");
  r.app.console("release");
  r.advance(20);
  CHECK_EQ(r.fake.spk_samples, size_t(4000));
  CHECK(r.app.model().body.find("Tone finished") != std::string::npos);
  r.app.console("cancel");
  r.app.console("talk");
  r.app.console("release");
  CHECK(r.app.model().color_test);
  CHECK_EQ(r.fake.fb[100 * 320 + 10], uint16_t(0xf800));
  CHECK_EQ(r.fake.fb[100 * 320 + 150], uint16_t(0x001f));
  r.app.close_settings();
  CHECK(r.app.open_settings());
  for (int i = 0; i < 3; ++i) r.app.console("cancel");
  r.app.console("talk");
  r.app.console("release");
  CHECK(r.fake.mic_on);
  r.server(R"({"type":"prompt","id":"local-check","text":"Continue?"})");
  CHECK(!r.fake.mic_on);
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK(!r.app.open_settings());
}

TEST("settings: title hold and menu swipe work without starting a recording") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  hg::TouchGestures touch(r.app);
  touch.set_swipe_cancel(false);
  touch.update(true, 100, 4, r.fake.clock);
  r.advance(1100);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.screen() == hg::Screen::Settings);
  CHECK(!r.fake.mic_on);
  CHECK_EQ(r.app.model().detail, std::string("Speaker volume"));
  touch.update(true, 100, 80, r.fake.clock);
  touch.update(true, 100, 150, r.fake.clock + 30);
  touch.update(false, 0, 0, r.fake.clock + 40);
  CHECK_EQ(r.app.model().detail, std::string("Screen brightness"));
  touch.update(true, 100, 4, r.fake.clock);
  r.advance(1100);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.settings_open());
  CHECK(r.app.screen() == hg::Screen::Ready);
}

TEST("touch: holding the speaker button mutes and unmutes; a tap opens quick controls") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  CHECK(r.app.model().speaker_button);
  CHECK(r.app.speaker_button_hit(32, 54));
  CHECK(!r.app.speaker_button_hit(32, 10));  // the title bar stays the settings handle
  CHECK(!r.app.speaker_button_hit(200, 150));
  CHECK_EQ(r.fake.volume, 70);
  hg::TouchGestures touch(r.app);

  touch.update(true, 32, 54, r.fake.clock);
  CHECK(r.app.model().speaker_pressed);
  r.advance(100);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.muted());
  CHECK(!r.app.model().speaker_pressed);
  CHECK(r.app.screen() == hg::Screen::Controls);
  CHECK(r.app.quick_controls_open());
  r.app.close_quick_controls();

  touch.update(true, 34, 50, r.fake.clock);
  r.advance(450);
  touch.tick(r.fake.clock);
  CHECK(r.app.muted());
  CHECK(r.app.model().muted);
  CHECK_EQ(r.fake.volume, 0);
  CHECK(!r.fake.mic_on);  // the hold never became TALK
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.fake.last("audio.start") == nullptr);
  CHECK_EQ(r.app.model().hint, std::string("Speaker off"));
  CHECK_EQ(r.app.console("get mute"), std::string(R"(@value {"key":"mute","value":"1"})"));

  hg::Hal hal = r.fake.hal();
  hg::App again(hal, Rig::touch_profile());
  again.begin();
  CHECK(again.muted());

  // The agent may change the volume; only the user unmutes.
  r.server(R"({"type":"action","id":"v1","name":"speaker.volume","args":{"percent":40}})");
  CHECK_EQ(r.fake.volume, 0);
  CHECK_EQ(r.app.console("set mute 2"), std::string("@error mute must be 0 or 1"));
  CHECK_EQ(r.app.console("set mute 0"), std::string("@ok mute"));
  CHECK_EQ(r.fake.volume, 40);

  // Sliding off the button leaves mute alone and doesn't talk.
  touch.update(true, 32, 54, r.fake.clock);
  touch.update(true, 32, 90, r.fake.clock);
  r.advance(600);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.muted());
  CHECK(!r.fake.mic_on);
}

TEST("touch: a long reply carries the speaker button in its header") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.server(R"({"type":"turn.start","turn":"a1"})");
  r.server(R"({"type":"reply","turn":"a1","text":"A reply long enough to need the text layout, so it has a header band with the indicator on the left."})");
  r.advance(200);
  CHECK(!r.app.model().hero);
  CHECK(!r.app.speaker_button_hit(32, 54));  // the indicator lives there now
  CHECK(r.app.speaker_button_hit(300, 42));
  CHECK(r.app.speaker_button_hit(300, 55));
  CHECK(!r.app.speaker_button_hit(300, 60));  // the reply's first line, under the header
}

TEST("touch: the speaker button stays pressed through a hold, and a swipe from it still cancels") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  hg::TouchGestures touch(r.app);
  touch.update(true, 32, 54, r.fake.clock);
  r.advance(460);
  touch.tick(r.fake.clock);
  CHECK(r.app.muted());
  CHECK(r.app.model().speaker_pressed);  // the finger is still on it
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.model().speaker_pressed);

  // The app's clock passes 0.4 s while the lift is still on its way: still a tap.
  touch.update(true, 32, 54, r.fake.clock);
  r.advance(410);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.muted());
  CHECK(r.app.screen() == hg::Screen::Controls);
  CHECK(r.app.muted());
  r.app.close_quick_controls();

  // Swiping down from the button is the cancel swipe, as anywhere else.
  r.app.submit_text("What's the weather?");
  CHECK(r.app.screen() == hg::Screen::Thinking);
  touch.update(true, 32, 54, r.fake.clock);
  touch.update(true, 34, 100, r.fake.clock);
  touch.update(true, 35, 130, r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.fake.last("cancel") != nullptr);
  CHECK(r.app.muted());
  CHECK(!r.app.model().speaker_pressed);
}

TEST("touch: a round screen keeps its speaker button inside the glass") {
  Rig r(Rig::touch_profile());
  r.fake.make_round(466);
  r.bring_online(true);
  CHECK(r.app.model().speaker_button);
  CHECK(r.app.speaker_button_hit(112, 134));  // the mascot screen's button, top left of the square
  const uint16_t bg = r.fake.fb[static_cast<size_t>(233 * 466)];
  CHECK(r.fake.fb[static_cast<size_t>(134 * 466 + 112)] != bg);  // and it was drawn there
  int stray = 0;
  for (int y = 0; y < 466; ++y)
    for (int x = 0; x < 466; ++x) {
      const int dx = 2 * x + 1 - 466, dy = 2 * y + 1 - 466;
      if (dx * dx + dy * dy > 466 * 466) stray += r.fake.fb[static_cast<size_t>(y * 466 + x)] != bg;
    }
  CHECK_EQ(stray, 0);
}

TEST("settings: a speaker check that ends by itself keeps a muted speaker muted") {
  Rig r;
  r.bring_online(true);
  CHECK_EQ(r.app.console("set mute 1"), std::string("@ok mute"));
  CHECK_EQ(r.fake.volume, 0);
  CHECK(r.app.open_settings());
  for (int i = 0; i < 4; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Speaker check"));
  r.app.console("talk");
  r.app.console("release");
  CHECK_EQ(r.fake.volume, 70);  // the tone is heard even while muted
  r.advance(20);
  CHECK(r.app.model().body.find("Tone finished") != std::string::npos);
  CHECK_EQ(r.fake.volume, 0);
}

TEST("power key: turns the screen off and on; replies keep it off, a question wakes it") {
  Rig r(Rig::touch_profile());
  r.fake.backlight = true;
  r.bring_online(true);
  CHECK_EQ(r.fake.brightness, 100);
  r.app.on_power_key();
  CHECK_EQ(r.fake.brightness, 0);
  r.server(R"({"type":"turn.start","turn":"a1"})");
  r.server(R"({"type":"reply","turn":"a1","text":"Still listening with the screen off."})");
  r.advance(1000);
  CHECK_EQ(r.fake.brightness, 0);
  r.app.on_power_key();
  CHECK_EQ(r.fake.brightness, 100);

  // Off again: the next touch only wakes it, without talking.
  r.app.on_power_key();
  CHECK_EQ(r.fake.brightness, 0);
  hg::TouchGestures touch(r.app);
  touch.update(true, 200, 150, r.fake.clock);
  r.advance(500);
  touch.tick(r.fake.clock);
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(!r.fake.mic_on);
  touch.update(false, 0, 0, r.fake.clock);

  r.app.on_power_key();
  r.server(R"({"type":"prompt","id":"q1","text":"Continue?"})");
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(r.app.screen() == hg::Screen::Prompt);
}

TEST("ui: the top bar shows the battery charge, or USB with no battery") {
  struct Supply : hg::Power {
    hg::PowerStatus status{true, 3900, 64, true, true};
    std::optional<hg::PowerStatus> read() override { return status; }
    bool power_off() override { return false; }
  } supply;
  Rig r;
  r.hal.power = &supply;
  r.bring_online(true);
  r.app.console("set battery_display both");
  r.advance(200);
  CHECK_EQ(int(r.app.model().battery), 64);
  CHECK(r.app.model().battery_charging);
  CHECK(!r.app.model().usb_power);
  const std::vector<uint16_t> charging(r.fake.fb.begin(), r.fake.fb.begin() + 320 * 22);
  supply.status = hg::PowerStatus{false, std::nullopt, std::nullopt, false, true};
  r.advance(5000);
  CHECK_EQ(int(r.app.model().battery), -1);
  CHECK(r.app.model().usb_power);
  CHECK(!std::equal(charging.begin(), charging.end(), r.fake.fb.begin()));  // the top bar was redrawn
}

TEST("ui: icons mark the keys beside the screen, and the microphone lights while recording") {
  hg::DeviceProfile p = Rig::touch_profile();
  p.talk_key = {'r', -60};
  p.power_key = {'r', 60};
  Rig r(p);
  r.bring_online(true);
  r.advance(200);
  // 320x240 at scale 2: the 7x11 microphone sits 6 px from the right edge, centred 60 px above the middle.
  auto mic_pixel = [&] { return r.fake.fb[static_cast<size_t>((120 - 60 - 11 + 2) * 320 + (320 - 6 - 14 + 6))]; };
  const uint16_t dim = hg::rgb565(132, 146, 160), green = hg::rgb565(61, 214, 140);
  CHECK_EQ(mic_pixel(), dim);
  // The 9x8 power symbol, centred 60 px below the middle: its stem, one row down.
  CHECK(r.fake.fb[static_cast<size_t>((120 + 60 - 8 + 2) * 320 + (320 - 6 - 18 + 8))] == dim);
  hg::TouchGestures touch(r.app);
  touch.update(true, 160, 150, r.fake.clock);
  r.advance(200);
  touch.tick(r.fake.clock);
  r.advance(100);
  CHECK(r.app.screen() == hg::Screen::Listening);
  CHECK_EQ(mic_pixel(), green);
}

TEST("ui: rounded corners keep the bars' text and status clear of the glass edge") {
  Rig r(Rig::touch_profile());
  r.fake.width = 368;
  r.fake.height = 448;
  r.fake.corner_radius = 40;
  r.fake.fb.assign(368 * 448, 0);
  r.app.console("set name Luis Martos");
  r.bring_online(true);
  r.advance(200);
  const uint16_t bar = hg::rgb565(24, 31, 42);
  int checked = 0;
  for (int y = 0; y < 448; ++y) {
    const double d = std::min(y + 0.5, 448 - y - 0.5), k = 40 - d;
    if (d >= 28) continue;  // the bars are 28 px tall here (22 plus the corner pad)
    const int cut = static_cast<int>(40 - std::sqrt(40.0 * 40.0 - k * k) + 0.999);
    for (int x = 0; x < cut; ++x) {
      for (int edge : {x, 367 - x}) {
        const uint16_t px = r.fake.fb[static_cast<size_t>(y * 368 + edge)];
        CHECK(px == bar);  // nothing but the bar's own colour under the curve
        ++checked;
      }
    }
  }
  CHECK(checked > 0);
  bool name_drawn = false;  // the name still starts near the left, just clear of the curve
  for (int y = 8; y < 22 && !name_drawn; ++y)
    for (int x = 20; x < 40; ++x) name_drawn |= r.fake.fb[static_cast<size_t>(y * 368 + x)] != bar;
  CHECK(name_drawn);
}

TEST("ui: an emissive panel keeps everything around the face pure black") {
  Rig r(Rig::touch_profile());
  r.fake.emissive = true;
  r.bring_online(true);
  r.advance(200);
  CHECK(r.app.model().hero);
  CHECK_EQ(r.fake.fb[static_cast<size_t>(1 * 320 + 160)], uint16_t(0));    // top bar, above its text
  CHECK_EQ(r.fake.fb[static_cast<size_t>(100 * 320 + 310)], uint16_t(0));  // beside the face
  CHECK_EQ(r.fake.fb[static_cast<size_t>(238 * 320 + 2)], uint16_t(0));                            // bottom bar
  CHECK(r.fake.fb[static_cast<size_t>(54 * 320 + 32)] != 0);  // the speaker button stays visible
  size_t lit = 0;
  for (uint16_t px : r.fake.fb) lit += px != 0;
  CHECK(lit > 2000);  // the face and the text are still drawn
}

// The settings target of a round panel: where the UI square sits, and the hold target inside it.
struct RoundTarget {
  int diameter, left, top, width, height;
};
constexpr RoundTarget kRound360{360, 120, 53, 120, 36};
constexpr RoundTarget kRound466{466, 112, 68, 240, 36};

static void check_round_target_gestures(const RoundTarget& t) {
  Rig r(Rig::touch_profile());
  r.fake.make_round(t.diameter);
  r.bring_online(true);
  const int right = t.left + t.width - 1, bottom = t.top + t.height - 1, cx = t.left + t.width / 2;
  CHECK(r.app.settings_title_hit(t.left, t.top));
  CHECK(r.app.settings_title_hit(right, bottom));
  CHECK(!r.app.settings_title_hit(t.left - 1, t.top + 1));
  CHECK(!r.app.settings_title_hit(right + 1, t.top + 1));
  CHECK(!r.app.settings_title_hit(cx, t.top - 1));
  CHECK(!r.app.settings_title_hit(cx, bottom + 1));
  hg::TouchGestures touch(r.app);
  // Holding the target opens settings without ever starting the microphone.
  touch.update(true, cx, t.top + 10, r.fake.clock);
  r.advance(200);
  touch.tick(r.fake.clock);
  CHECK(!r.fake.mic_on);
  r.advance(900);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(r.app.settings_open());
  CHECK(!r.fake.mic_on);
  // And closes it again.
  touch.update(true, cx, t.top + 10, r.fake.clock);
  r.advance(1100);
  touch.tick(r.fake.clock);
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.settings_open());
  // Just outside the target is still hold-to-talk.
  touch.update(true, right + 1, t.top + 10, r.fake.clock);
  r.advance(200);
  touch.tick(r.fake.clock);
  CHECK(r.fake.mic_on);
  r.app.console("cancel");
  touch.update(false, 0, 0, r.fake.clock);
  CHECK(!r.app.settings_open());
}

static void check_round_header_label(const RoundTarget& t) {
  FakeHal display;
  display.make_round(t.diameter);
  hg::Ui ui(display);
  hg::UiModel m;
  m.screen = hg::Screen::Ready;
  m.link = hg::Link::Online;
  ui.render(m);
  const auto top = [&]() {
    return std::vector<uint16_t>(display.fb.begin() + t.top * t.diameter,
                                 display.fb.begin() + (t.top + t.height) * t.diameter);
  };
  const auto ready = top();
  m.screen = hg::Screen::Settings;
  ui.render(m);
  CHECK(top() != ready);
  m.screen = hg::Screen::Ready;
  ui.render(m);
  CHECK(top() == ready);
}

TEST("settings: round 360 target holds without recording and leaves TALK outside it") {
  check_round_target_gestures(kRound360);
}

TEST("settings: round 466 target holds without recording and leaves TALK outside it") {
  check_round_target_gestures(kRound466);
}

TEST("settings: round header redraws its return label and restores settings label") {
  check_round_header_label(kRound360);
  check_round_header_label(kRound466);
}

TEST("settings: round target is drawn only while the hold works") {
  Rig r(Rig::touch_profile());
  r.fake.make_round(466);
  r.bring_online(true);
  const auto band = [&] {
    return std::vector<uint16_t>(r.fake.fb.begin() + kRound466.top * 466,
                                 r.fake.fb.begin() + (kRound466.top + kRound466.height) * 466);
  };
  const auto shown = band();
  r.server(R"({"type":"turn.start","turn":"t"})");
  r.server(R"({"type":"prompt","id":"q1","text":"Continue?"})");
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK(band() != shown);  // the label is hidden while a hold would do nothing
  r.advance(700);
  r.app.on_button(hg::Button::Talk, true);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.app.screen() == hg::Screen::Thinking);
  CHECK(band() == shown);
}

TEST("settings: rectangular boards keep the full-width title strip and their header") {
  Rig r(Rig::touch_profile());  // 320x240: scale 2, so the strip is 22 px tall
  r.bring_online(true);
  CHECK(r.app.settings_title_hit(0, 0));
  CHECK(r.app.settings_title_hit(319, 21));
  CHECK(!r.app.settings_title_hit(319, 22));
  CHECK(!r.app.settings_title_hit(160, 22));
  FakeHal display;
  hg::Ui ui(display);
  hg::UiModel m;
  m.screen = hg::Screen::Ready;
  m.link = hg::Link::Online;
  ui.render(m);
  const auto top = [&]() {
    return std::vector<uint16_t>(display.fb.begin(), display.fb.begin() + 22 * 320);
  };
  const auto ready = top();
  m.screen = hg::Screen::Settings;
  ui.render(m);
  CHECK(top() == ready);  // no BACK TO HERMES label on a rectangular header
}

TEST("power: idle screen dims, sleeps and consumes the wake input without recording") {
  Rig r;
  r.fake.backlight = true;
  r.bring_online(true);
  CHECK_EQ(r.app.console("set screen_timeout 30"), std::string("@ok screen_timeout"));
  CHECK_EQ(r.app.console("set screen_timeout -1"), std::string("@error screen_timeout must be 0..3600 seconds"));
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 10);
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 0);
  r.app.on_button(hg::Button::Talk, true);
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(!r.fake.mic_on);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.fake.last("audio.start") == nullptr);
  r.app.console("talk");
  CHECK(r.fake.mic_on);
  r.advance(1000);
  r.app.console("cancel");
  r.app.console("release");
  r.server(R"({"type":"ping"})");
  r.advance(30000);
  CHECK_EQ(r.fake.brightness, 0);
  r.server(R"({"type":"prompt","id":"wake","text":"Continue?"})");
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(r.app.screen() == hg::Screen::Prompt);
  r.advance(30000);
  CHECK_EQ(r.fake.brightness, 100);
}

TEST("power: a dark screen sleeps the panel, which wakes before its backlight returns") {
  Rig r;
  r.fake.backlight = true;
  r.bring_online(true);
  r.app.on_power_key();
  CHECK(r.fake.asleep);
  CHECK_EQ(r.fake.brightness_at_sleep_change, 0);
  r.server(R"({"type":"turn.start","turn":"a1"})");
  r.server(R"({"type":"reply","turn":"a1","text":"Said with the screen off."})");
  r.server(R"({"type":"turn.end","turn":"a1","outcome":"success"})");
  r.advance(1000);
  CHECK(r.fake.asleep);
  CHECK_EQ(r.fake.sleep_changes, 1);
  r.app.on_power_key();
  CHECK(!r.fake.asleep);
  CHECK_EQ(r.fake.brightness_at_sleep_change, 0);
  CHECK_EQ(r.fake.brightness, 100);

  // The idle timer: dimming leaves the panel awake, going dark puts it to sleep.
  r.app.console("set screen_timeout 30");
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 10);
  CHECK(!r.fake.asleep);
  r.server(R"({"type":"ping"})");
  r.advance(15000);
  CHECK(r.fake.asleep);
  CHECK_EQ(r.fake.sleep_changes, 3);
  r.app.on_button(hg::Button::Talk, true);
  CHECK(!r.fake.asleep);
  CHECK_EQ(r.fake.brightness, 100);
  r.app.on_button(hg::Button::Talk, false);

  // A setting changed over USB lights it again.
  r.app.on_power_key();
  CHECK(r.fake.asleep);
  r.app.console("set brightness 60");
  CHECK(!r.fake.asleep);
  CHECK_EQ(r.fake.brightness_at_sleep_change, 0);
  CHECK_EQ(r.fake.brightness, 60);
  CHECK_EQ(r.fake.sleep_changes, 6);

  // A question stays on screen through the power key.
  r.server(R"({"type":"prompt","id":"q1","text":"Continue?"})");
  r.app.on_power_key();
  CHECK(!r.fake.asleep);
  CHECK_EQ(r.fake.brightness, 60);
  CHECK_EQ(r.fake.sleep_changes, 6);
}

namespace {
// A PMIC whose power key the board can only see as short presses.
struct KeyPower : hg::Power {
  int presses = 0;
  std::optional<hg::PowerStatus> read() override { return hg::PowerStatus{true, 3900, 70, false, false}; }
  bool power_off() override { return true; }
  bool take_key_press() override {
    if (!presses) return false;
    --presses;
    return true;
  }
};
}  // namespace

TEST("power: the power key turns the screen off and back on, without a screen timeout") {
  KeyPower key;
  Rig r;
  r.fake.backlight = true;
  r.hal.power = &key;
  r.bring_online(true);
  CHECK_EQ(r.fake.brightness, 100);
  key.presses = 1;
  r.advance(100);
  CHECK_EQ(r.fake.brightness, 0);
  for (int i = 0; i < 4; ++i) {  // a minute with the server alive
    r.server(R"({"type":"ping"})");
    r.advance(15000);
  }
  CHECK_EQ(r.fake.brightness, 0);  // stays off: no timeout brings it back
  key.presses = 1;
  r.advance(100);
  CHECK_EQ(r.fake.brightness, 100);
  for (int i = 0; i < 4; ++i) {
    r.server(R"({"type":"ping"})");
    r.advance(15000);
  }
  CHECK_EQ(r.fake.brightness, 100);  // and stays on
}

TEST("power: other input wakes a screen the power key turned off, and only wakes it") {
  KeyPower key;
  Rig r;
  r.fake.backlight = true;
  r.hal.power = &key;
  r.bring_online(true);
  key.presses = 1;
  r.advance(100);
  CHECK_EQ(r.fake.brightness, 0);
  r.app.on_button(hg::Button::Talk, true);
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(!r.fake.mic_on);
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.fake.last("audio.start") == nullptr);
}

TEST("power: a prompt turns a screen the power key turned off back on") {
  KeyPower key;
  Rig r;
  r.fake.backlight = true;
  r.hal.power = &key;
  r.bring_online(true);
  key.presses = 1;
  r.advance(100);
  CHECK_EQ(r.fake.brightness, 0);
  r.server(R"({"type":"prompt","id":"wake","text":"Continue?"})");
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(r.app.screen() == hg::Screen::Prompt);
}

TEST("power: a dark screen stays dark while the connection drops and comes back") {
  KeyPower key;
  Rig r;
  r.fake.backlight = true;
  r.hal.power = &key;
  r.bring_online(true);
  key.presses = 1;
  r.advance(100);
  CHECK_EQ(r.fake.brightness, 0);
  r.app.on_transport_closed("gone");
  r.advance(5000);
  CHECK_EQ(r.fake.brightness, 0);  // reconnecting in the dark (a commute must not light it)
  r.app.on_network(false, "Wi-Fi lost");
  r.app.on_network(true, "192.168.1.146");
  r.advance(5000);
  CHECK_EQ(r.fake.brightness, 0);
  r.app.on_button(hg::Button::Talk, true);  // the user still wakes it
  CHECK_EQ(r.fake.brightness, 100);
  r.app.on_button(hg::Button::Talk, false);
}

TEST("power: a lit screen stays lit while reconnecting, as before") {
  Rig r;
  r.fake.backlight = true;
  r.bring_online(true);
  CHECK_EQ(r.app.console("set screen_timeout 30"), std::string("@ok screen_timeout"));
  r.app.on_transport_closed("gone");
  r.advance(60000);  // reconnect attempts fail: still not settled
  CHECK_EQ(r.fake.brightness, 100);
}

TEST("power: the power key brings a dimmed screen back to full brightness") {
  KeyPower key;
  Rig r;
  r.fake.backlight = true;
  r.hal.power = &key;
  r.bring_online(true);
  CHECK_EQ(r.app.console("set screen_timeout 30"), std::string("@ok screen_timeout"));
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 10);
  key.presses = 1;
  r.advance(100);
  CHECK_EQ(r.fake.brightness, 100);
}

TEST("power: an idle settings menu sleeps on every view; the wake input restores it where it was") {
  Rig r;
  r.fake.backlight = true;
  r.bring_online(true);
  CHECK_EQ(r.app.console("set screen_timeout 30"), std::string("@ok screen_timeout"));
  CHECK(r.app.open_settings());
  CHECK_EQ(r.app.model().detail, std::string("Speaker volume"));
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 10);  // dims halfway, menu still open
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 0);   // and goes dark: no settings view holds the display awake
  CHECK(r.app.settings_open());
  // The first input only wakes; the menu is still open, on the same item.
  r.app.on_button(hg::Button::Talk, true);
  CHECK_EQ(r.fake.brightness, 100);
  CHECK(r.app.settings_open());
  CHECK_EQ(r.app.model().detail, std::string("Speaker volume"));
  r.app.on_button(hg::Button::Talk, false);
  CHECK(r.fake.last("audio.start") == nullptr);
  // A running hardware check sleeps too: the meter pauses while dark and the
  // wake input brings the same check back.
  for (int i = 0; i < 3; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Microphone check"));
  r.app.console("talk");
  r.app.console("release");
  CHECK(r.fake.mic_on);
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 10);
  r.advance(15000);
  CHECK_EQ(r.fake.brightness, 0);   // sleeps even with the meter running
  CHECK(r.fake.mic_on);             // the check itself keeps running
  r.app.on_button(hg::Button::Talk, true);
  CHECK_EQ(r.fake.brightness, 100);
  CHECK_EQ(r.app.model().detail, std::string("Microphone check"));  // same check restored
  r.app.on_button(hg::Button::Talk, false);
  r.app.console("cancel");
  // Wi-Fi setup is not the settings menu: the user is copying instructions.
  r.app.console("settings close");
  CHECK(!r.app.settings_open());
  r.app.on_wifi_setup = [] { return "Temporary setup network"; };
  CHECK(r.app.start_wifi_setup());
  r.advance(30000);
  CHECK_EQ(r.fake.brightness, 100);
}

TEST("power: failed readings replace stale data and shutdown requires a second local selection") {
  struct Battery : hg::Power {
    bool failed = false;
    int shutdowns = 0;
    std::optional<hg::PowerStatus> read() override {
      if (failed) return std::nullopt;
      return hg::PowerStatus{true, 3850, 65, false, false};
    }
    bool power_off() override { ++shutdowns; return true; }
  } battery;
  Rig r;
  r.hal.power = &battery;
  r.bring_online(true);
  Value status;
  CHECK(hg::json::parse(r.app.status_json(), status));
  CHECK_EQ(status["power"]["battery_mv"].as_int(), int64_t(3850));
  r.advance(5000);
  CHECK_EQ((*r.fake.last("state"))["sensors"]["battery_percent"].as_int(), int64_t(65));
  battery.failed = true;
  r.advance(5000);
  CHECK(hg::json::parse(r.app.status_json(), status));
  CHECK(!status["power"]["available"].as_bool());
  CHECK(status["power"]["battery_mv"].is_null());
  CHECK((*r.fake.last("state"))["sensors"]["battery_mv"].is_null());
  r.app.open_settings();
  for (int i = 0; i < 10; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Power off"));
  r.app.console("talk"); r.app.console("release");
  CHECK_EQ(battery.shutdowns, 0);
  r.app.console("talk"); r.app.console("release");
  CHECK_EQ(battery.shutdowns, 1);
}

TEST("battery indicator: the top band shows the level, colours charging and low, and hides without a reading") {
  for (bool round : {false, true}) {
    FakeHal display;
    if (round) display.make_round(466);
    hg::Ui ui(display);
    const int w = display.width;
    const int y0 = 0, y1 = round ? 68 : 22;  // round: the panel above the UI square; else the top bar
    const auto top = [&] {
      return std::vector<uint16_t>(display.fb.begin() + y0 * w, display.fb.begin() + y1 * w);
    };
    const auto count = [&](uint16_t color) {
      int n = 0;
      for (uint16_t px : top()) n += px == color;
      return n;
    };
    hg::UiModel m;
    m.screen = hg::Screen::Ready;
    m.link = hg::Link::Network;  // a yellow dot, so red and green below come from the battery
    ui.render(m);
    const auto none = top();
    const uint16_t red = hg::rgb565(242, 95, 92), green = hg::rgb565(61, 214, 140);
    m.battery = 65;
    ui.render(m);
    CHECK(top() != none);
    CHECK_EQ(count(red), 0);
    CHECK_EQ(count(green), 0);
    m.battery = 8;
    m.battery_low = true;
    ui.render(m);
    CHECK(count(red) > 0);  // low: red fill and text
    CHECK_EQ(count(green), 0);
    m.battery_charging = true;
    ui.render(m);
    CHECK(count(green) > 0);  // charging: green fill, and the text is no longer red
    CHECK_EQ(count(red), 0);
    // Percentage only: no icon, so charging turns the text green instead.
    m.battery_icon = false;
    ui.render(m);
    CHECK(count(green) > 0);
    const auto text_only = top();
    m.battery_icon = true;
    m.battery_text = false;
    ui.render(m);
    CHECK(top() != text_only);
    CHECK(count(green) > 0);  // icon only: the fill
    m.battery_text = true;
    m.battery = -1;
    m.battery_low = m.battery_charging = false;
    ui.render(m);
    CHECK(top() == none);
    if (round) {
      // Centred near the top edge, every lit pixel inside the circle.
      m.battery = 100;
      ui.render(m);
      int min_x = w, max_x = 0, min_y = y1;
      for (int y = 0; y < y1; ++y)
        for (int x = 0; x < w; ++x)
          if (display.fb[static_cast<size_t>(y * w + x)] != none[static_cast<size_t>(y * w + x)]) {
            min_x = std::min(min_x, x); max_x = std::max(max_x, x); min_y = std::min(min_y, y);
            const int dx = 2 * x + 1 - w, dy = 2 * y + 1 - w;
            CHECK(dx * dx + dy * dy < w * w);
          }
      CHECK(std::abs((min_x + max_x) / 2 - w / 2) <= 2);
      CHECK(min_y < 20);
    }
  }
}

TEST("display: an emissive panel leaves its background unlit; a backlit one keeps near black") {
  for (bool emissive : {false, true}) {
    FakeHal display;
    display.make_round(466);
    display.emissive = emissive;
    hg::Ui ui(display);
    hg::UiModel m;
    m.screen = hg::Screen::Ready;
    m.hero = true;
    ui.render(m);
    const uint16_t corner = display.fb[0], centre_edge = display.fb[static_cast<size_t>(233 * 466 + 120)];
    CHECK_EQ(corner == 0, emissive);  // outside the UI square
    CHECK_EQ(centre_edge == 0, emissive);  // inside it, beside the mascot
  }
}

TEST("battery indicator: off by default, follows readings once chosen, and each select picks the next style") {
  struct Battery : hg::Power {
    hg::PowerStatus status{true, 3850, 65, false, false};
    std::optional<hg::PowerStatus> read() override { return status; }
    bool power_off() override { return true; }
  } battery;
  Rig r;
  r.hal.power = &battery;
  r.bring_online(true);
  CHECK_EQ(int(r.app.model().battery), -1);  // off until the user picks a style
  CHECK(r.fake.kv.find("battery_display") == r.fake.kv.end());
  CHECK_EQ(r.app.console("set battery_display both"), std::string("@ok battery_display"));
  CHECK_EQ(int(r.app.model().battery), 65);
  CHECK(r.app.model().battery_icon && r.app.model().battery_text);
  CHECK(!r.app.model().battery_low);
  battery.status = hg::PowerStatus{true, 3400, 7, false, false};
  r.advance(5000);
  CHECK_EQ(int(r.app.model().battery), 7);
  CHECK(r.app.model().battery_low);
  battery.status = hg::PowerStatus{true, 3400, 7, true, true};  // on USB and charging: no longer low
  r.advance(5000);
  CHECK(r.app.model().battery_charging);
  CHECK(!r.app.model().battery_low);
  battery.status = hg::PowerStatus{false, std::nullopt, 0, false, true};  // no battery fitted
  r.advance(5000);
  CHECK_EQ(int(r.app.model().battery), -1);
  battery.status = hg::PowerStatus{true, 3850, 65, false, false};
  r.advance(5000);
  CHECK_EQ(int(r.app.model().battery), 65);
  CHECK_EQ(r.app.console("set battery_display maybe"),
           std::string("@error battery_display must be icon, percentage, both or off"));
  CHECK_EQ(r.app.console("set battery_display off"), std::string("@ok battery_display"));
  CHECK_EQ(r.fake.kv["battery_display"], std::string("off"));
  CHECK_EQ(int(r.app.model().battery), -1);
  // Each select on the battery page moves to the next style, saves it, and stays on the page.
  r.app.open_settings();
  for (int i = 0; i < 8; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Battery and power"));
  CHECK(r.app.model().body.find("Indicator: Off\nTALK to change") != std::string::npos);  // a button board
  struct Step { const char* saved; const char* shown; bool icon, text; };
  for (const Step& step : {Step{"icon", "Icon", true, false}, Step{"percentage", "Percent", false, true},
                           Step{"both", "Both", true, true}, Step{"off", "Off", true, true},
                           Step{"icon", "Icon", true, false}}) {
    r.app.console("talk"); r.app.console("release");
    CHECK_EQ(r.fake.kv["battery_display"], std::string(step.saved));
    CHECK(r.app.model().body.find(std::string("Indicator: ") + step.shown + "\n") != std::string::npos);
    CHECK_EQ(r.app.model().detail, std::string("Battery and power"));
    CHECK_EQ(int(r.app.model().battery), std::string(step.saved) == "off" ? -1 : 65);
    CHECK_EQ(r.app.model().battery_icon, step.icon);
    CHECK_EQ(r.app.model().battery_text, step.text);
  }
  r.app.console("settings close");
  r.app.console("set battery_display both");
  CHECK_EQ(int(r.app.model().battery), 65);
}

TEST("battery indicator: the battery page offers it only when a percentage can appear") {
  struct Battery : hg::Power {
    std::optional<hg::PowerStatus> status;
    std::optional<hg::PowerStatus> read() override { return status; }
    bool power_off() override { return true; }
  } battery;
  Rig r;
  r.hal.power = &battery;
  r.bring_online(true);
  r.app.open_settings();
  for (int i = 0; i < 8; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Battery and power"));
  for (const auto& reading : {std::optional<hg::PowerStatus>{},                                      // no readings
                              std::optional<hg::PowerStatus>{hg::PowerStatus{false, std::nullopt, 0, false, true}},  // no battery
                              std::optional<hg::PowerStatus>{hg::PowerStatus{true, 3850, std::nullopt, false, false}}}) {  // no percentage
    battery.status = reading;
    r.advance(5000);
    CHECK(r.app.model().body.find("Indicator") == std::string::npos);
    r.app.console("talk"); r.app.console("release");
    CHECK(r.fake.kv.find("battery_display") == r.fake.kv.end());  // a select changes nothing
    CHECK_EQ(r.app.model().detail, std::string("Battery and power"));
  }
  battery.status = hg::PowerStatus{true, 3850, 65, false, false};
  r.advance(5000);
  CHECK(r.app.model().body.find("Indicator: Off") != std::string::npos);
  r.app.console("talk"); r.app.console("release");
  CHECK_EQ(r.fake.kv["battery_display"], std::string("icon"));
}

TEST("battery indicator: touch screens say tap") {
  struct Battery : hg::Power {
    std::optional<hg::PowerStatus> read() override { return hg::PowerStatus{true, 3850, 65, false, false}; }
    bool power_off() override { return true; }
  } battery;
  Rig r(Rig::touch_profile());
  r.hal.power = &battery;
  r.bring_online(true);
  r.app.open_settings();
  for (int i = 0; i < 8; ++i) r.app.console("cancel");
  CHECK_EQ(r.app.model().detail, std::string("Battery and power"));
  CHECK(r.app.model().body.find("Indicator: Off\nTap to change") != std::string::npos);
}

TEST("battery indicator: boards without a power driver have no battery page") {
  Rig r;
  r.bring_online(true);
  r.app.open_settings();
  for (int i = 0; i < 20; ++i) {
    CHECK(r.app.model().detail != "Battery and power");
    r.app.console("cancel");
  }
  CHECK_EQ(int(r.app.model().battery), -1);
}

TEST("power: a peripheral rail cannot be selected as device power-off") {
  struct PeripheralRail : hg::Power {
    int shutdowns = 0;
    std::optional<hg::PowerStatus> read() override { return hg::PowerStatus{}; }
    bool can_power_off() const override { return false; }
    bool power_off() override { ++shutdowns; return true; }
  } rail;
  Rig r;
  r.hal.power = &rail;
  r.bring_online(true);
  CHECK(r.app.open_settings());
  for (int i = 0; i < 10; ++i) r.app.console("cancel");
  CHECK(r.app.model().detail != "Power off");
  r.app.console("talk"); r.app.console("release");
  r.app.console("talk"); r.app.console("release");
  CHECK_EQ(rail.shutdowns, 0);
}

TEST("Wi-Fi setup: bounded credentials require the current session and never replace valid output on failure") {
  hg::WifiCredentials out;
  std::string error;
  const std::string body = R"({"nonce":"current","ssid":"Kitchen","password":"example pass","server":"ws://192.168.1.20:8765/gadget"})";
  CHECK(hg::parse_wifi_setup(body, "current", out, error));
  CHECK_EQ(std::string(out.ssid), std::string("Kitchen"));
  CHECK_EQ(std::string(out.password), std::string("example pass"));
  CHECK_EQ(std::string(out.server), std::string("ws://192.168.1.20:8765/gadget"));
  CHECK(!hg::parse_wifi_setup(body, "expired", out, error));
  CHECK(!hg::parse_wifi_setup(body, "", out, error));
  for (const std::string& url : {"http://example.com", "ws://", "ws://host:0", "ws://host:65536",
                                 "ws://user:pass@host", "ws://host/#secret", "ws://host\n/path"}) {
    Value form;
    CHECK(hg::json::parse(body, form));
    form.set("server", url);
    CHECK(!hg::parse_wifi_setup(form.dump(), "current", out, error));
  }
  Value form;
  CHECK(hg::json::parse(body, form));
  form.set("ssid", std::string(33, 'x'));
  CHECK(!hg::parse_wifi_setup(form.dump(), "current", out, error));
  form.set("ssid", std::string("x\0y", 3));
  CHECK(!hg::parse_wifi_setup(form.dump(), "current", out, error));
  CHECK_EQ(std::string(out.ssid), std::string("Kitchen"));
  form.set("ssid", std::string(32, 'x')).set("password", "").set("server", "wss://[::1]:8765/gadget");
  CHECK(hg::parse_wifi_setup(form.dump(), "current", out, error));
  CHECK_EQ(std::string(out.password), std::string());
  form.set("password", "short");
  CHECK(!hg::parse_wifi_setup(form.dump(), "current", out, error));
  form.set("password", std::string(64, 'a'));
  CHECK(hg::parse_wifi_setup(form.dump(), "current", out, error));
  form.set("password", std::string(64, 'z'));
  CHECK(!hg::parse_wifi_setup(form.dump(), "current", out, error));
  CHECK(!hg::parse_wifi_setup(std::string(1025, ' '), "current", out, error));
}

TEST("Wi-Fi setup: private instructions stay out of diagnostics and prompts close the temporary network") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  int closed = 0;
  r.app.on_wifi_setup = [] {
    return "Network: Hermes-test\nPassword: private-setup-key";
  };
  r.app.on_wifi_setup_ap = [] { return hg::WifiSetupAp{"Hermes-test", "private-setup-key"}; };
  r.app.on_wifi_setup_close = [&] { ++closed; };
  CHECK(r.app.start_wifi_setup());
  CHECK(r.app.screen() == hg::Screen::Setup);
  CHECK(r.app.model().body.find("private-setup-key") != std::string::npos);
  const hg::qr::Code expected = hg::qr::encode("WIFI:T:WPA;S:Hermes-test;P:private-setup-key;;");
  CHECK(r.app.model().qr != nullptr);
  if (r.app.model().qr) CHECK(r.app.model().qr->modules == expected.modules);
  CHECK(r.app.console("diag").find("private-setup-key") == std::string::npos);
  CHECK(r.app.status_json().find("private-setup-key") == std::string::npos);
  r.app.console("talk"); r.app.console("release");
  CHECK(!r.fake.mic_on);
  hg::TouchGestures touch(r.app);
  touch.set_swipe_cancel(false);
  touch.update(true, 100, 50, r.fake.clock);
  touch.update(true, 100, 150, r.fake.clock + 30);
  touch.update(false, 0, 0, r.fake.clock + 40);
  CHECK_EQ(closed, 1);
  CHECK(!r.app.wifi_setup_open());
  CHECK(r.app.model().qr == nullptr);
  CHECK(r.app.start_wifi_setup());
  r.server(R"({"type":"prompt","id":"setup-test","text":"Continue?"})");
  CHECK_EQ(closed, 2);
  CHECK(!r.app.wifi_setup_open());
  CHECK(r.app.screen() == hg::Screen::Prompt);
  CHECK(!r.app.start_wifi_setup());
}

TEST("Wi-Fi setup: the screen carries a scannable code for the temporary network") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.app.on_wifi_setup = [] { return "Network: Hermes-test\nPassword: private-setup-key"; };
  r.app.on_wifi_setup_ap = [] {
    hg::WifiSetupAp ap;
    ap.ssid = "Hermes-test";
    ap.password = "private-setup-key";
    return ap;
  };
  CHECK(r.app.start_wifi_setup());
  CHECK(r.app.screen() == hg::Screen::Setup);
  const hg::qr::Code* code = r.app.model().qr;
  CHECK(code != nullptr && code->ok());
  // The code encodes exactly the credentials the screen prints.
  if (code) {
    CHECK_EQ(code->size, hg::qr::encode(hg::qr::payload("Hermes-test", "private-setup-key")).size);
  }
  // The credentials still reach neither diagnostics nor status.
  CHECK(r.app.console("diag").find("private-setup-key") == std::string::npos);
  CHECK(r.app.status_json().find("private-setup-key") == std::string::npos);
  // Closing the screen drops the code.
  r.app.close_wifi_setup();
  CHECK(r.app.model().qr == nullptr);
}

TEST("Wi-Fi setup: a port without credentials still shows the text screen") {
  Rig r(Rig::touch_profile());
  r.bring_online(true);
  r.app.on_wifi_setup = [] { return "Temporary setup network"; };
  // No on_wifi_setup_ap: the text screen must still work, just without a code.
  CHECK(r.app.start_wifi_setup());
  CHECK(r.app.screen() == hg::Screen::Setup);
  CHECK(r.app.model().qr == nullptr);
  CHECK(r.app.model().body.find("Temporary setup network") != std::string::npos);
}

TEST("Wi-Fi setup: the code is drawn inside the content band, dark on light") {
  Rig r(Rig::touch_profile());
  r.fake.make_round(466);
  r.bring_online(true);
  r.app.on_wifi_setup = [] { return "Network: Hermes-test\nPassword: private-setup-key"; };
  r.app.on_wifi_setup_ap = [] {
    hg::WifiSetupAp ap;
    ap.ssid = "Hermes-test";
    ap.password = "private-setup-key";
    return ap;
  };
  CHECK(r.app.start_wifi_setup());
  r.advance(200);
  const hg::qr::Code* code = r.app.model().qr;
  CHECK(code != nullptr);
  if (!code) return;
  // The code is drawn: count pure-black and pure-white pixels. The renderer
  // draws modules as black on a white panel, which a camera needs.
  int black = 0, white = 0;
  for (int y = 0; y < 466; ++y) {
    for (int x = 0; x < 466; ++x) {
      uint16_t p = r.fake.fb[static_cast<size_t>(y * 466 + x)];
      if (p == 0x0000) ++black;
      if (p == 0xFFFF) ++white;
    }
  }
  CHECK(black > 100);        // the modules
  CHECK(white > black / 2);  // the panel and quiet zone around them
  int left = 466, top = 466, right = -1, bottom = -1;
  for (int y = 0; y < 466; ++y) for (int x = 0; x < 466; ++x) {
    if (r.fake.fb[static_cast<size_t>(y * 466 + x)] == 0xffff) {
      left = std::min(left, x); top = std::min(top, y);
      right = std::max(right, x); bottom = std::max(bottom, y);
    }
  }
  const int cells = code->size + 8;
  const int scale = (right - left + 1) / cells;
  CHECK(scale >= 3);
  CHECK_EQ(right - left + 1, cells * scale);
  CHECK_EQ(bottom - top + 1, cells * scale);
  if (scale < 3) return;
  for (int cy = 0; cy < cells; ++cy) for (int cx = 0; cx < cells; ++cx) {
    const bool dark = cx >= 4 && cy >= 4 && cx < cells - 4 && cy < cells - 4 && code->at(cx - 4, cy - 4);
    for (int dy = 0; dy < scale; ++dy) for (int dx = 0; dx < scale; ++dx)
      CHECK_EQ(r.fake.fb[static_cast<size_t>((top + cy * scale + dy) * 466 + left + cx * scale + dx)],
               dark ? uint16_t(0) : uint16_t(0xffff));
  }
}

TEST("QR content changes at the same size redraw the setup screen") {
  FakeHal display;
  display.make_round(466);
  hg::Ui ui(display);
  hg::qr::Code first = hg::qr::encode("first"), second = hg::qr::encode("other");
  CHECK_EQ(first.size, second.size);
  hg::UiModel model;
  model.screen = hg::Screen::Setup;
  model.qr = &first;
  ui.render(model);
  const auto before = display.fb;
  model.qr = &second;
  ui.render(model);
  CHECK(before != display.fb);
}

TEST("Round USB indicator appears without a battery and clears again") {
  FakeHal display;
  display.make_round(466);
  hg::Ui ui(display);
  hg::UiModel model;
  ui.render(model);
  const auto before = display.fb;
  model.usb_power = true;
  ui.render(model);
  CHECK(before != display.fb);
  model.usb_power = false;
  ui.render(model);
  CHECK(before == display.fb);
}

TEST("Waking a dark display requests a network retry once") {
  Rig r(Rig::touch_profile());
  r.fake.backlight = true;
  r.bring_online(true);
  int retries = 0;
  r.app.on_network_retry = [&] { ++retries; };
  r.app.on_power_key();
  CHECK(r.app.wake_display());
  CHECK_EQ(retries, 1);
  CHECK(!r.app.wake_display());
  CHECK_EQ(retries, 1);
}

// The setup screen as the ESP32 port fills it, rendered with or without a code.
static std::vector<uint16_t> setup_screen(int width, int height, bool round, const hg::qr::Code* code) {
  FakeHal display;
  if (round) {
    display.make_round(width);
  } else {
    display.width = width;
    display.height = height;
    display.fb.assign(static_cast<size_t>(width * height), 0);
  }
  hg::Ui ui(display);
  hg::UiModel m;
  m.screen = hg::Screen::Setup;
  m.headline = "Wi-Fi setup";
  m.detail = "Connect your phone";
  m.body = "Network: Hermes-A1B2\nPassword: 3f9c2a1b4d5e6f70\nOpen http://192.168.4.1\nAvailable for 10 minutes.";
  m.qr = code;
  ui.render(m);
  return display.fb;
}

TEST("Wi-Fi setup: a code that does not fit beside the instructions leaves the text screen") {
  const hg::qr::Code code = hg::qr::encode(hg::qr::payload("Hermes-A1B2", "3f9c2a1b4d5e6f70"));
  // 128x128 (AIPI Lite) and 320x240 (BOX-3, CoreS3): the instructions take the room
  // a scannable code needs, so the screen is the text one, pixel for pixel.
  CHECK(setup_screen(128, 128, false, &code) == setup_screen(128, 128, false, nullptr));
  CHECK(setup_screen(320, 240, false, &code) == setup_screen(320, 240, false, nullptr));
  // 240x240 and the 466 round panel fit the code beside every instruction line.
  CHECK(setup_screen(240, 240, false, &code) != setup_screen(240, 240, false, nullptr));
  CHECK(setup_screen(466, 466, true, &code) != setup_screen(466, 466, true, nullptr));
}

TEST("Wi-Fi setup: opening from USB releases an active talk button") {
  Rig r;
  r.bring_online(true);
  r.app.console("set screen_timeout 30");
  r.app.on_wifi_setup = [] { return "Temporary setup network"; };
  r.app.on_button(hg::Button::Talk, true);
  CHECK(r.fake.mic_on);
  CHECK(r.app.start_wifi_setup());
  CHECK(!r.fake.mic_on);
  r.app.on_button(hg::Button::Talk, false);
  r.app.on_button(hg::Button::Cancel, true);
  r.app.on_button(hg::Button::Cancel, false);
  CHECK(!r.app.wifi_setup_open());
  r.advance(30000);
  CHECK_EQ(r.fake.brightness, 0);
}

TEST("app: a setting that can't be saved is reported, not silently kept in memory") {
  Rig r;
  r.app.begin();
  r.fake.storage_full = true;
  CHECK_EQ(r.app.console("set name Kitchen"), std::string("@error could not save name"));
  CHECK(r.app.console("get name").find("\"value\":\"\"") != std::string::npos);
  r.fake.storage_full = false;
  CHECK_EQ(r.app.console("set name Kitchen"), std::string("@ok name"));
  CHECK(r.app.console("get name").find("Kitchen") != std::string::npos);
}

TEST("app: the device still gets an identity when its key can't be saved") {
  Rig r;
  r.fake.storage_full = true;
  r.app.begin();
  CHECK(!r.app.device_id().empty());
  CHECK(r.fake.kv.count("device_key") == 0);
}
