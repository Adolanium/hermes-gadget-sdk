// The device's side of a relay session over the phone's Bluetooth channel.
#include <string>
#include <vector>

#include "check.hpp"
#include "hg/json.hpp"
#include "hg/protocol.hpp"
#include "hg/relay.hpp"
#include "hg/relay_link.hpp"

using hg::relay::FrameType;

namespace {

struct FakeEncoder : hg::AudioEncoder {
  uint32_t rate = 0;
  size_t last_samples = 0;
  bool fail = false;
  const char* format() const override { return "opus"; }
  bool begin(uint32_t r) override {
    rate = r;
    return true;
  }
  int encode(const int16_t*, size_t samples, uint8_t* out, size_t max_out) override {
    last_samples = samples;
    if (fail || max_out < 3) return -1;
    out[0] = 0xf8;
    out[1] = 0xff;
    out[2] = 0xfe;
    return 3;
  }
};

struct Rig {
  struct Sent {
    FrameType type;
    std::vector<uint8_t> payload;
    bool bulk;
  };
  std::vector<Sent> sent;
  bool refuse = false;
  int opened = 0;
  std::vector<std::string> texts, closes;
  std::vector<std::vector<uint8_t>> binaries;
  FakeEncoder encoder;
  hg::RelayLink link;

  Rig()
      : link(
            [this](const uint8_t* d, size_t n, bool bulk) {
              if (refuse) return false;
              hg::relay::FrameDecoder dec;
              dec.feed(d, n, [&](const hg::relay::Frame& f) {
                sent.push_back(Sent{f.type, std::vector<uint8_t>(f.payload, f.payload + f.len), bulk});
              });
              return true;
            },
            hg::RelayLink::Events{[this] { ++opened; }, [this](std::string_view t) { texts.emplace_back(t); },
                                  [this](const uint8_t* d, size_t n) { binaries.emplace_back(d, d + n); },
                                  [this](std::string_view why) { closes.emplace_back(why); }},
            &encoder, 16000) {}

  void phone(FrameType type, const std::string& payload = {}) {
    std::vector<uint8_t> f;
    hg::relay::append_frame(f, type, reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
    link.on_bytes(f.data(), f.size());
  }
  void phone_bytes(FrameType type, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> f;
    hg::relay::append_frame(f, type, payload.data(), payload.size());
    link.on_bytes(f.data(), f.size());
  }
  void open_session() {
    link.start("ws://hermes.local:8765/gadget", "hermes-gadget.v1", 0);
    phone(FrameType::Opened);
  }
};

std::vector<uint8_t> mic_frame(size_t samples) {
  std::vector<uint8_t> f(hg::proto::kBinaryHeader + samples * 2, 0);
  hg::proto::write_binary_header(f.data(), hg::proto::Channel::Audio, 3, 10);
  return f;
}

}  // namespace

TEST("relay link: start sends open with the URL and subprotocol, then waits for opened") {
  Rig r;
  r.link.start("ws://hermes.local:8765/gadget", "hermes-gadget.v1", 0);
  CHECK(r.link.active());
  CHECK(!r.link.open());
  CHECK_EQ(r.sent.size(), size_t(1));
  CHECK(r.sent[0].type == FrameType::Open);
  hg::json::Value v;
  CHECK(hg::json::parse(std::string(r.sent[0].payload.begin(), r.sent[0].payload.end()), v));
  CHECK_EQ(v["url"].as_string(), std::string("ws://hermes.local:8765/gadget"));
  CHECK_EQ(v["subprotocol"].as_string(), std::string("hermes-gadget.v1"));
  CHECK(!r.link.send_text("{\"type\":\"hello\"}"));  // nothing passes before opened
  r.phone(FrameType::Opened);
  CHECK(r.link.open());
  CHECK_EQ(r.opened, 1);
}

TEST("relay link: text and binary pass both ways once open") {
  Rig r;
  r.open_session();
  CHECK(r.link.send_text("{\"type\":\"hello\"}"));
  CHECK(r.sent.back().type == FrameType::Text);
  CHECK(!r.sent.back().bulk);
  r.phone(FrameType::Text, "{\"type\":\"welcome\"}");
  CHECK_EQ(r.texts.size(), size_t(1));
  CHECK_EQ(r.texts[0], std::string("{\"type\":\"welcome\"}"));
  r.phone_bytes(FrameType::Binary, {0x01, 0x07, 0x05, 0x00, 0xaa});
  CHECK_EQ(r.binaries.size(), size_t(1));
  CHECK_EQ(r.binaries[0].size(), size_t(5));
}

TEST("relay link: a 40 ms mic frame goes as mic-opus with its header kept") {
  Rig r;
  r.open_session();
  CHECK_EQ(r.encoder.rate, uint32_t(16000));
  const auto f = mic_frame(640);
  CHECK(r.link.send_binary(f.data(), f.size()));
  CHECK(r.sent.back().type == FrameType::MicOpus);
  CHECK(r.sent.back().bulk);
  CHECK_EQ(r.encoder.last_samples, size_t(640));
  const std::vector<uint8_t> want = {0x01, 0x03, 0x0a, 0x00, 0xf8, 0xff, 0xfe};
  CHECK(r.sent.back().payload == want);
}

TEST("relay link: odd-sized frames, other channels and encoder failures go as plain binary") {
  Rig r;
  r.open_session();
  const auto tail = mic_frame(100);  // the short last frame of a recording
  CHECK(r.link.send_binary(tail.data(), tail.size()));
  CHECK(r.sent.back().type == FrameType::Binary);
  std::vector<uint8_t> image(8, 0);
  hg::proto::write_binary_header(image.data(), hg::proto::Channel::Image, 1, 0);
  CHECK(r.link.send_binary(image.data(), image.size()));
  CHECK(r.sent.back().type == FrameType::Binary);
  r.encoder.fail = true;
  const auto f = mic_frame(640);
  CHECK(r.link.send_binary(f.data(), f.size()));
  CHECK(r.sent.back().type == FrameType::Binary);
  CHECK_EQ(r.sent.back().payload.size(), f.size());
}

TEST("relay link: a refused write is reported to the caller") {
  Rig r;
  r.open_session();
  r.refuse = true;
  CHECK(!r.link.send_text("x"));
  const auto f = mic_frame(640);
  CHECK(!r.link.send_binary(f.data(), f.size()));
}

TEST("relay link: closed from the phone ends the session once, with its reason") {
  Rig r;
  r.open_session();
  r.phone(FrameType::Closed, "{\"reason\":\"url\",\"detail\":\"server mismatch\"}");
  CHECK(!r.link.active());
  CHECK_EQ(r.closes.size(), size_t(1));
  CHECK_EQ(r.closes[0], std::string("relay url: server mismatch"));
  CHECK_EQ(r.link.last_error(), std::string("url: server mismatch"));
  r.link.channel_lost();
  CHECK_EQ(r.closes.size(), size_t(1));
}

TEST("relay link: close sends closed and ends the session") {
  Rig r;
  r.open_session();
  r.link.close("peer", "device closed");
  CHECK(r.sent.back().type == FrameType::Closed);
  CHECK(!r.link.active());
  CHECK_EQ(r.closes.size(), size_t(1));
}

TEST("relay link: losing the channel ends the session with reason peer") {
  Rig r;
  r.open_session();
  r.link.channel_lost();
  CHECK_EQ(r.closes.size(), size_t(1));
  CHECK_EQ(r.closes[0], std::string("relay peer: channel closed"));
}

TEST("relay link: a garbled stream closes with decode") {
  Rig r;
  r.open_session();
  const uint8_t junk[] = {0x42, 0x00, 0x00, 0x01, 0x00};
  r.link.on_bytes(junk, sizeof junk);
  CHECK(!r.link.active());
  CHECK(r.sent.back().type == FrameType::Closed);
  CHECK_EQ(r.closes[0].find("relay decode"), size_t(0));
}

TEST("relay link: pings every 10 s, answers the phone's pings, and times out after three missed pongs") {
  Rig r;
  r.open_session();
  r.phone_bytes(FrameType::Ping, {7, 0, 0, 0});
  CHECK(r.sent.back().type == FrameType::Pong);
  CHECK(r.sent.back().payload == std::vector<uint8_t>({7, 0, 0, 0}));
  r.link.tick(9999);
  CHECK(r.sent.back().type == FrameType::Pong);  // no ping yet
  r.link.tick(10000);
  CHECK(r.sent.back().type == FrameType::Ping);
  r.phone_bytes(FrameType::Pong, r.sent.back().payload);
  r.link.tick(20000);
  r.link.tick(30000);
  r.link.tick(40000);
  CHECK(r.link.active());  // three pings unanswered so far
  r.link.tick(50000);
  CHECK(!r.link.active());
  CHECK_EQ(r.closes[0], std::string("relay timeout: no pong"));
}

TEST("relay link: frames only the device sends are refused from the phone") {
  Rig r;
  r.open_session();
  r.phone(FrameType::Open, "{}");
  CHECK(!r.link.active());
  CHECK_EQ(r.closes[0].find("relay decode"), size_t(0));
}
