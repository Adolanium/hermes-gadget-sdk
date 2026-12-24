// Frames on the Bluetooth L2CAP channel between the device and the phone app
// that relays its Hermes session (docs/protocol.md#relay-over-bluetooth):
// [u8 type][u24 length, big-endian][payload].
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace hg::relay {

enum class FrameType : uint8_t { Open = 0x01, Opened = 0x02, Closed = 0x03, Text = 0x04, Binary = 0x05, MicOpus = 0x06, Ping = 0x07, Pong = 0x08 };

constexpr size_t kHeader = 4;
constexpr size_t kMaxPayload = 64 * 1024;

bool known_type(uint8_t type);

// Appends one frame to out. False, with out unchanged, when payload is over kMaxPayload.
bool append_frame(std::vector<uint8_t>& out, FrameType type, const uint8_t* payload, size_t len);

struct Frame {
  FrameType type;
  const uint8_t* payload;  // valid only during the callback
  size_t len;
};

// Turns the channel's byte stream back into frames, however it was split.
class FrameDecoder {
 public:
  enum class Error : uint8_t { None, UnknownType, TooLong };
  // Calls on_frame for each complete frame, in order. False once the stream is
  // broken; it stays broken until reset().
  bool feed(const uint8_t* data, size_t len, const std::function<void(const Frame&)>& on_frame);
  Error error() const { return error_; }
  void reset();

 private:
  std::vector<uint8_t> buf_;
  Error error_ = Error::None;
};

}  // namespace hg::relay
