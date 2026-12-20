// Relay frames on the Bluetooth channel to the phone (docs/protocol.md#relay-over-bluetooth).
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "check.hpp"
#include "hg/json.hpp"
#include "hg/relay.hpp"

namespace {

std::vector<uint8_t> unhex(const std::string& s) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoul(s.substr(i, 2), nullptr, 16)));
  return out;
}

hg::json::Value vectors() {
  std::ifstream f(HG_RELAY_VECTORS);
  std::stringstream ss;
  ss << f.rdbuf();
  hg::json::Value v;
  hg::json::parse(ss.str(), v);
  return v;
}

}  // namespace

TEST("relay: every golden vector encodes to its frame and decodes back") {
  const hg::json::Value doc = vectors();
  const hg::json::Value& list = doc["vectors"];
  CHECK(list.size() == 8);
  for (size_t i = 0; i < list.size(); ++i) {
    const auto& vec = list[i];
    const auto type = static_cast<hg::relay::FrameType>(vec["type"].as_int());
    const std::vector<uint8_t> payload = unhex(vec["payload_hex"].as_string());
    const std::vector<uint8_t> frame = unhex(vec["frame_hex"].as_string());
    std::vector<uint8_t> out;
    CHECK(hg::relay::append_frame(out, type, payload.data(), payload.size()));
    CHECK(out == frame);
    hg::relay::FrameDecoder d;
    int seen = 0;
    CHECK(d.feed(frame.data(), frame.size(), [&](const hg::relay::Frame& f) {
      ++seen;
      CHECK(f.type == type);
      CHECK(std::vector<uint8_t>(f.payload, f.payload + f.len) == payload);
    }));
    CHECK_EQ(seen, 1);
  }
}

TEST("relay: the decoder joins frames split at every byte") {
  std::vector<uint8_t> stream;
  const uint8_t a[] = {1, 2, 3};
  hg::relay::append_frame(stream, hg::relay::FrameType::Text, a, sizeof a);
  hg::relay::append_frame(stream, hg::relay::FrameType::Opened, nullptr, 0);
  hg::relay::FrameDecoder d;
  std::vector<hg::relay::FrameType> types;
  for (uint8_t b : stream) CHECK(d.feed(&b, 1, [&](const hg::relay::Frame& f) { types.push_back(f.type); }));
  CHECK_EQ(types.size(), size_t(2));
  CHECK(types[0] == hg::relay::FrameType::Text);
  CHECK(types[1] == hg::relay::FrameType::Opened);
}

TEST("relay: an unknown type or an oversize length stops the decoder") {
  hg::relay::FrameDecoder d;
  const uint8_t bad_type[] = {0x42, 0, 0, 0};
  CHECK(!d.feed(bad_type, sizeof bad_type, [](const hg::relay::Frame&) {}));
  CHECK(d.error() == hg::relay::FrameDecoder::Error::UnknownType);
  const uint8_t ok[] = {0x02, 0, 0, 0};
  CHECK(!d.feed(ok, sizeof ok, [](const hg::relay::Frame&) {}));  // stays failed until reset
  d.reset();
  CHECK(d.feed(ok, sizeof ok, [](const hg::relay::Frame&) {}));
  const uint8_t too_long[] = {0x04, 0x01, 0x00, 0x01};  // 65,537 bytes
  CHECK(!d.feed(too_long, sizeof too_long, [](const hg::relay::Frame&) {}));
  CHECK(d.error() == hg::relay::FrameDecoder::Error::TooLong);
}

TEST("relay: append_frame refuses a payload over 64 KiB") {
  std::vector<uint8_t> big(hg::relay::kMaxPayload + 1), out;
  CHECK(!hg::relay::append_frame(out, hg::relay::FrameType::Binary, big.data(), big.size()));
  CHECK(out.empty());
  big.resize(hg::relay::kMaxPayload);
  CHECK(hg::relay::append_frame(out, hg::relay::FrameType::Binary, big.data(), big.size()));
  CHECK_EQ(out.size(), hg::relay::kMaxPayload + hg::relay::kHeader);
}
