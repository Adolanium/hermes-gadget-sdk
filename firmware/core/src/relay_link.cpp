#include "hg/relay_link.hpp"

#include <cstring>
#include <utility>

#include "hg/json.hpp"
#include "hg/protocol.hpp"

namespace hg {

using relay::FrameType;

RelayLink::RelayLink(Write write, Events events, AudioEncoder* encoder, uint32_t mic_rate)
    : write_(std::move(write)), events_(std::move(events)), encoder_(encoder), mic_rate_(mic_rate) {}

bool RelayLink::frame(FrameType type, const uint8_t* payload, size_t len, bool bulk) {
  out_.clear();
  if (!relay::append_frame(out_, type, payload, len)) return false;
  return write_(out_.data(), out_.size(), bulk);
}

void RelayLink::start(std::string_view url, std::string_view subprotocol, uint32_t now_ms) {
  decoder_.reset();
  missed_ = 0;
  last_ping_ = now_ms;
  state_ = State::AwaitingOpened;
  encoder_ready_ = encoder_ && encoder_->begin(mic_rate_);
  json::Value open = json::Value::object();
  open.set("url", std::string(url)).set("subprotocol", std::string(subprotocol));
  const std::string body = open.dump();
  if (!frame(FrameType::Open, reinterpret_cast<const uint8_t*>(body.data()), body.size(), false)) {
    end("peer", "could not queue open");
  }
}

void RelayLink::on_bytes(const uint8_t* data, size_t len) {
  if (state_ == State::Idle) return;  // nothing is expected between sessions
  if (!decoder_.feed(data, len, [this](const relay::Frame& f) { handle(f); })) close("decode", "bad frame from the phone");
}

void RelayLink::handle(const relay::Frame& f) {
  if (state_ == State::Idle) return;
  const std::string_view body(reinterpret_cast<const char*>(f.payload), f.len);
  switch (f.type) {
    case FrameType::Opened:
      if (state_ == State::AwaitingOpened) {
        state_ = State::Open;
        if (events_.opened) events_.opened();
      }
      return;
    case FrameType::Closed: {
      std::string reason = "peer", detail;
      json::Value v;
      if (json::parse(body, v) && v.is_object()) {
        if (!v["reason"].as_string().empty()) reason = v["reason"].as_string();
        detail = v["detail"].as_string();
      }
      end(reason, detail);
      return;
    }
    case FrameType::Text:
      if (state_ == State::Open && events_.text) events_.text(body);
      return;
    case FrameType::Binary:
      if (state_ == State::Open && events_.binary) events_.binary(f.payload, f.len);
      return;
    case FrameType::Ping:
      frame(FrameType::Pong, f.payload, f.len, false);
      return;
    case FrameType::Pong:
      missed_ = 0;
      return;
    case FrameType::Open:
    case FrameType::MicOpus:
      close("decode", "unexpected frame from the phone");
      return;
  }
}

bool RelayLink::send_text(std::string_view text) {
  if (state_ != State::Open) return false;
  return frame(FrameType::Text, reinterpret_cast<const uint8_t*>(text.data()), text.size(), false);
}

bool RelayLink::opus_frame_size(size_t samples) const {
  if (!samples || mic_rate_ == 0 || (samples * 1000) % mic_rate_ != 0) return false;
  const size_t ms = samples * 1000 / mic_rate_;
  return ms == 10 || ms == 20 || ms == 40 || ms == 60;
}

bool RelayLink::send_binary(const uint8_t* data, size_t len) {
  if (state_ != State::Open) return false;
  proto::BinaryFrame b{};
  if (encoder_ready_ && proto::parse_binary(data, len, b) && b.channel == proto::Channel::Audio && b.payload_len % 2 == 0 &&
      opus_frame_size(b.payload_len / 2)) {
    packet_.resize(proto::kBinaryHeader + kMaxOpusPacket);
    std::memcpy(packet_.data(), data, proto::kBinaryHeader);
    const int n = encoder_->encode(reinterpret_cast<const int16_t*>(b.payload), b.payload_len / 2,
                                   packet_.data() + proto::kBinaryHeader, kMaxOpusPacket);
    if (n > 0) return frame(FrameType::MicOpus, packet_.data(), proto::kBinaryHeader + static_cast<size_t>(n), true);
  }
  return frame(FrameType::Binary, data, len, true);
}

void RelayLink::close(std::string_view reason, std::string_view detail) {
  if (state_ == State::Idle) return;
  json::Value v = json::Value::object();
  v.set("reason", std::string(reason)).set("detail", std::string(detail));
  const std::string body = v.dump();
  frame(FrameType::Closed, reinterpret_cast<const uint8_t*>(body.data()), body.size(), false);  // best effort
  end(reason, detail);
}

void RelayLink::channel_lost() {
  decoder_.reset();
  end("peer", "channel closed");
}

void RelayLink::end(std::string_view reason, std::string_view detail) {
  if (state_ == State::Idle) return;
  state_ = State::Idle;
  last_error_ = std::string(reason);
  if (!detail.empty()) last_error_ += ": " + std::string(detail);
  if (events_.closed) events_.closed("relay " + last_error_);
}

void RelayLink::tick(uint32_t now_ms) {
  if (state_ == State::Idle || now_ms - last_ping_ < kPingMs) return;
  if (missed_ >= kMaxMissedPongs) {
    close("timeout", "no pong");
    return;
  }
  last_ping_ = now_ms;
  const uint32_t seq = ping_seq_++;
  const uint8_t p[4] = {static_cast<uint8_t>(seq), static_cast<uint8_t>(seq >> 8), static_cast<uint8_t>(seq >> 16),
                        static_cast<uint8_t>(seq >> 24)};
  ++missed_;
  frame(FrameType::Ping, p, sizeof p, false);
}

}  // namespace hg
