// The other parsers that take bytes from outside: binary WebSocket frames, the Bluetooth relay's
// byte stream, and the setup page's form. The first byte picks how the stream is split.
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fuzz.hpp"
#include "hg/protocol.hpp"
#include "hg/relay.hpp"
#include "hg/setup.hpp"

namespace {

struct Decoded {
  std::vector<uint8_t> frames;  // every frame, re-encoded
  hg::relay::FrameDecoder::Error error = hg::relay::FrameDecoder::Error::None;
};

Decoded decode(const uint8_t* data, size_t size, size_t step) {
  Decoded out;
  hg::relay::FrameDecoder decoder;
  for (size_t at = 0; at < size; at += step) {
    const bool ok = decoder.feed(data + at, std::min(step, size - at), [&](const hg::relay::Frame& f) {
      FUZZ_CHECK(hg::relay::known_type(static_cast<uint8_t>(f.type)));
      FUZZ_CHECK(hg::relay::append_frame(out.frames, f.type, f.payload, f.len));
    });
    if (!ok) break;
  }
  out.error = decoder.error();
  return out;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (!size) return 0;
  const size_t step = 1 + data[0];
  ++data;
  --size;

  hg::proto::BinaryFrame frame;
  if (hg::proto::parse_binary(data, size, frame)) {
    FUZZ_CHECK(size >= hg::proto::kBinaryHeader);
    FUZZ_CHECK(frame.payload_len == size - hg::proto::kBinaryHeader);
    uint8_t header[hg::proto::kBinaryHeader];
    hg::proto::write_binary_header(header, frame.channel, frame.stream, frame.seq);
    FUZZ_CHECK(std::equal(header, header + sizeof header, data));
  }

  // The relay's frames are the same however the channel split them, and are what was sent.
  const Decoded whole = decode(data, size, std::max<size_t>(size, 1));
  const Decoded split = decode(data, size, step);
  FUZZ_CHECK(whole.error == split.error);
  FUZZ_CHECK(whole.frames == split.frames);
  FUZZ_CHECK(whole.frames.size() <= size);
  FUZZ_CHECK(std::equal(whole.frames.begin(), whole.frames.end(), data));

  hg::WifiCredentials credentials;
  std::string error;
  const std::string_view body(reinterpret_cast<const char*>(data), size);
  if (!hg::parse_wifi_setup(body, "nonce", credentials, error)) FUZZ_CHECK(!error.empty());
  return 0;
}
