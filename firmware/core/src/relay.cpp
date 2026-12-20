#include "hg/relay.hpp"

namespace hg::relay {

bool known_type(uint8_t type) { return type >= 0x01 && type <= 0x08; }

bool append_frame(std::vector<uint8_t>& out, FrameType type, const uint8_t* payload, size_t len) {
  if (len > kMaxPayload) return false;
  out.push_back(static_cast<uint8_t>(type));
  out.push_back(static_cast<uint8_t>(len >> 16));
  out.push_back(static_cast<uint8_t>(len >> 8));
  out.push_back(static_cast<uint8_t>(len));
  if (len) out.insert(out.end(), payload, payload + len);
  return true;
}

bool FrameDecoder::feed(const uint8_t* data, size_t len, const std::function<void(const Frame&)>& on_frame) {
  if (error_ != Error::None) return false;
  buf_.insert(buf_.end(), data, data + len);
  size_t at = 0;
  while (buf_.size() - at >= kHeader) {
    const uint8_t* h = buf_.data() + at;
    if (!known_type(h[0])) {
      error_ = Error::UnknownType;
      break;
    }
    const size_t n = (size_t(h[1]) << 16) | (size_t(h[2]) << 8) | size_t(h[3]);
    if (n > kMaxPayload) {
      error_ = Error::TooLong;
      break;
    }
    if (buf_.size() - at - kHeader < n) break;
    on_frame(Frame{static_cast<FrameType>(h[0]), h + kHeader, n});
    at += kHeader + n;
  }
  if (error_ != Error::None) {
    buf_.clear();
    return false;
  }
  buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(at));
  return true;
}

void FrameDecoder::reset() {
  buf_.clear();
  error_ = Error::None;
}

}  // namespace hg::relay
