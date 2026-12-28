// The whole device app against a hostile or broken server.
//
// The input is a script, one step per line, so seeds are readable and the fuzzer can move steps
// around. The first character says what happens, the rest is its argument:
//   {...}   a text message from the server (any line that starts with "{")
//   b       a binary frame from the server, the bytes as they are
//   t<n>    n * 10 ms pass (at most 4 s)
//   k<c>    a key: T/t TALK down/up, C/c CANCEL, U/u UP, D/d DOWN
//   m<n>    n * 10 ms of microphone sound
//   x       the connection closes        o       it opens again
//   >       a console command
//   p<n>    the panel and features the device has (first line only)
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fuzz.hpp"
#include "hg/app.hpp"

namespace {

constexpr size_t kMaxSteps = 200;
constexpr size_t kImageSlot = 64 * 1024;

struct Device : hg::Display, hg::AudioIn, hg::AudioOut, hg::Transport, hg::Storage, hg::System {
  // System
  uint32_t clock = 1000;
  uint32_t now_ms() override { return clock; }
  void random_bytes(uint8_t* out, size_t len) override {
    for (size_t i = 0; i < len; ++i) out[i] = static_cast<uint8_t>(i);
  }
  void log(hg::LogLevel, std::string_view) override {}
  bool wall_time(hg::WallTime& out) override {
    out.year = 2026;
    out.hour = static_cast<uint8_t>(clock / 3600000 % 24);
    out.minute = static_cast<uint8_t>(clock / 60000 % 60);
    out.second = static_cast<uint8_t>(clock / 1000 % 60);
    return true;
  }

  // Transport. Everything the device sends has to be JSON the server can read.
  void connect(const std::string&, const std::string&) override {}
  bool send_text(std::string_view text) override {
    hg::json::Value sent;
    FUZZ_CHECK(hg::json::parse(text, sent));
    FUZZ_CHECK(sent["type"].is_string());
    return true;
  }
  bool send_binary(const uint8_t*, size_t) override { return true; }
  void close() override {}

  // Storage
  std::map<std::string, std::string> kv;
  std::optional<std::string> get(std::string_view key) override {
    auto it = kv.find(std::string(key));
    if (it == kv.end()) return std::nullopt;
    return it->second;
  }
  bool set(std::string_view key, std::string_view value) override {
    kv[std::string(key)] = std::string(value);
    return true;
  }
  void erase(std::string_view key) override { kv.erase(std::string(key)); }

  // Display. The framebuffer is exactly as large as the panel or its band, so a pixel drawn
  // outside it is a heap overflow the sanitizer reports.
  hg::DisplayInfo panel;
  int band_rows = 0, origin = 0;
  std::vector<uint16_t> fb;
  void make_panel(uint16_t width, uint16_t height, bool round, int rows) {
    panel.width = width;
    panel.height = height;
    panel.round = round;
    band_rows = rows;
    fb.assign(static_cast<size_t>(width) * (rows ? static_cast<size_t>(rows) : height), 0);
  }
  hg::DisplayInfo info() const override { return panel; }
  uint16_t* framebuffer() override { return fb.data(); }
  int framebuffer_rows() const override { return band_rows; }
  void set_frame_origin(int y) override { origin = y; }
  void flush(uint16_t y0, uint16_t y1) override {
    const int top = band_rows ? origin : 0, rows = band_rows ? band_rows : panel.height;
    FUZZ_CHECK(y0 <= y1 && y0 >= top && y1 <= top + rows && y1 <= panel.height);
  }

  // Microphone and speaker
  bool mic_on = false, playing = false;
  int16_t loudest = 0;
  bool start(uint32_t) override { return mic_on = true; }
  void stop() override { mic_on = false; }
  bool begin(uint32_t rate) override {
    FUZZ_CHECK(rate > 0);
    return playing = true;
  }
  void write(const int16_t* samples, size_t count) override {
    for (size_t i = 0; i < count; ++i) loudest = std::max(loudest, samples[i]);  // reads them all
  }
  void end() override { playing = false; }
  bool busy() const override { return playing; }
  void set_volume(uint8_t percent) override { FUZZ_CHECK(percent <= 100); }

  void abort() override { playing = false; }

  // Updater lives on its own subobject so speaker->abort() during OTA setup
  // does not clear the updater's in-progress flag.
  struct FakeUpdater : hg::Updater {
    size_t written = 0;
    bool updating = false;
    size_t capacity() const override { return kImageSlot; }
    bool begin(size_t size, std::string&) override {
      FUZZ_CHECK(size <= kImageSlot);
      written = 0;
      return updating = true;
    }
    bool write(const uint8_t*, size_t len, std::string&) override {
      FUZZ_CHECK(updating);
      written += len;
      FUZZ_CHECK(written <= kImageSlot);
      return true;
    }
    bool finish(std::string&) override {
      updating = false;
      return true;
    }
    void abort() override { updating = false; }
    void restart() override {}
  } updater;

  hg::Hal hal() {
    hg::Hal h;
    h.system = this;
    h.transport = this;
    h.storage = this;
    h.display = this;
    h.mic = this;
    h.speaker = this;
    h.updater = &updater;
    return h;
  }
};

int number(std::string_view text, int most) {
  int n = 0;
  for (char c : text) {
    if (c < '0' || c > '9' || n > most) break;
    n = n * 10 + (c - '0');
  }
  return std::min(n, most);
}

struct Session {
  Device device;
  hg::Hal hal;
  std::optional<hg::App> app;

  void begin(int variant) {
    hg::DeviceProfile p;
    p.board = "fuzz";
    p.default_server_url = "ws://hermes.local:8765/gadget";
    p.touch_screen = variant & 1;
    p.has_scroll_buttons = !(variant & 1);
    p.default_talk_mode = variant & 2 ? "tap" : "hold";
    p.colour_face_alloc = variant & 4 ? nullptr : std::malloc;
    p.recording_alloc = variant & 8 ? nullptr : std::malloc;
    switch (variant >> 4 & 3) {
      case 0: device.make_panel(160, 128, false, 0); break;
      case 1: device.make_panel(128, 128, true, 0); break;
      case 2: device.make_panel(240, 135, false, 27); break;
      default: device.make_panel(64, 48, false, 0); break;
    }
    hal = device.hal();
    app.emplace(hal, std::move(p));
    app->begin();
    app->on_network(true, "wifi");
    pass(100);
    app->on_transport_open();
  }

  void pass(int ticks) {
    for (int i = 0; i < ticks; ++i) {
      device.clock += 10;
      app->tick();
    }
  }

  void step(std::string_view line) {
    const std::string_view arg = line.substr(1);
    switch (line[0]) {
      case '{': app->on_transport_text(line); break;
      case 'b': {
        const std::vector<uint8_t> frame(arg.begin(), arg.end());  // exact size, for the sanitizer
        app->on_transport_binary(frame.data(), frame.size());
        break;
      }
      case 't': pass(number(arg, 400)); break;
      case 'k': {
        static constexpr std::string_view kKeys = "TCUD";
        static constexpr hg::Button kButtons[] = {hg::Button::Talk, hg::Button::Cancel, hg::Button::Up, hg::Button::Down};
        for (char c : arg.substr(0, 8)) {
          const bool down = c >= 'A' && c <= 'Z';
          const size_t i = kKeys.find(down ? c : static_cast<char>(c - 'a' + 'A'));
          if (i != std::string_view::npos) app->on_button(kButtons[i], down);
        }
        break;
      }
      case 'm': {
        std::vector<int16_t> sound(160);
        for (size_t i = 0; i < sound.size(); ++i) sound[i] = i & 8 ? 8000 : -8000;
        for (int i = number(arg, 100); i > 0 && device.mic_on; --i) {
          app->on_mic_samples(sound.data(), sound.size());
          pass(1);
        }
        break;
      }
      case 'x': app->on_transport_closed("closed"); break;
      case 'o': app->on_transport_open(); break;
      case '>': (void)app->console(arg, true); break;
      default: break;
    }
  }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  std::string_view script(reinterpret_cast<const char*>(data), size);
  Session session;
  int variant = 0;
  if (!script.empty() && script[0] == 'p') variant = number(script.substr(1), 63);
  session.begin(variant);
  for (size_t steps = 0; !script.empty() && steps < kMaxSteps; ++steps) {
    const size_t end = std::min(script.find('\n'), script.size());
    if (end) session.step(script.substr(0, end));
    script.remove_prefix(std::min(end + 1, script.size()));
  }
  session.pass(20);
  return 0;
}
