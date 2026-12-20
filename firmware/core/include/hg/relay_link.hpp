// The device's side of a relay session: the phone app opens the WebSocket to
// Hermes and passes frames both ways over a Bluetooth channel
// (docs/protocol.md#relay-over-bluetooth). Not thread-safe: the port serializes
// every call.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "hg/hal.hpp"
#include "hg/relay.hpp"

namespace hg {

class RelayLink {
 public:
  // Queues bytes for the channel. bulk marks media, which the port may refuse
  // first. False when refused.
  using Write = std::function<bool(const uint8_t* data, size_t len, bool bulk)>;
  struct Events {
    std::function<void()> opened;
    std::function<void(std::string_view)> text;
    std::function<void(const uint8_t*, size_t)> binary;
    std::function<void(std::string_view reason)> closed;  // once per session
  };

  static constexpr uint32_t kPingMs = 10000;
  static constexpr int kMaxMissedPongs = 3;
  static constexpr size_t kMaxOpusPacket = 400;

  RelayLink(Write write, Events events, AudioEncoder* encoder = nullptr, uint32_t mic_rate = 16000);

  // A new session on a channel that is open: sends `open`.
  void start(std::string_view url, std::string_view subprotocol, uint32_t now_ms);
  void on_bytes(const uint8_t* data, size_t len);
  bool send_text(std::string_view text);
  bool send_binary(const uint8_t* data, size_t len);
  // Sends `closed` and ends the session.
  void close(std::string_view reason, std::string_view detail);
  // The channel dropped: ends the session with reason "peer".
  void channel_lost();
  void tick(uint32_t now_ms);

  bool active() const { return state_ != State::Idle; }
  bool open() const { return state_ == State::Open; }
  const std::string& last_error() const { return last_error_; }

 private:
  enum class State : uint8_t { Idle, AwaitingOpened, Open };
  bool frame(relay::FrameType type, const uint8_t* payload, size_t len, bool bulk);
  void handle(const relay::Frame& f);
  void end(std::string_view reason, std::string_view detail);
  bool opus_frame_size(size_t samples) const;

  Write write_;
  Events events_;
  AudioEncoder* encoder_;
  uint32_t mic_rate_;
  bool encoder_ready_ = false;
  State state_ = State::Idle;
  relay::FrameDecoder decoder_;
  std::vector<uint8_t> out_, packet_;
  uint32_t last_ping_ = 0, ping_seq_ = 0;
  int missed_ = 0;
  std::string last_error_;
};

}  // namespace hg
