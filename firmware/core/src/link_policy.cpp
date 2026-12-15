#include "hg/link_policy.hpp"

namespace hg {

const char* link_mode_name(LinkMode mode) {
  switch (mode) {
    case LinkMode::Wifi: return "wifi";
    case LinkMode::Phone: return "phone";
    case LinkMode::Auto: break;
  }
  return "auto";
}

LinkMode parse_link_mode(std::string_view text) {
  if (text == "wifi") return LinkMode::Wifi;
  if (text == "phone") return LinkMode::Phone;
  return LinkMode::Auto;
}

const char* link_name(Link link) {
  switch (link) {
    case Link::Wifi: return "wifi";
    case Link::Phone: return "phone";
    case Link::None: break;
  }
  return "none";
}

void LinkPolicy::wifi_changed(bool up, uint32_t now_ms) {
  if (up) return;  // up isn't proof Hermes is reachable; a session or the check says so
  if (!wifi_bad_) {
    wifi_bad_ = true;
    wifi_bad_since_ = now_ms;
  }
  wifi_good_ = false;
}

void LinkPolicy::session_opened(Link link) {
  if (link == Link::Wifi) {
    wifi_bad_ = false;
    wifi_good_ = false;
  }
  phone_failed_ = false;
}

void LinkPolicy::session_failed(Link link, uint32_t now_ms) {
  if (link == Link::Wifi) {
    // A failed session after a good check restarts the clock: the check no longer holds.
    if (wifi_good_ || !wifi_bad_) {
      wifi_bad_ = true;
      wifi_bad_since_ = now_ms;
    }
    wifi_good_ = false;
    phone_failed_ = false;
  } else if (link == Link::Phone) {
    phone_failed_ = true;
  }
}

void LinkPolicy::wifi_probe(bool reached, uint32_t now_ms) {
  if (!reached) {
    wifi_good_ = false;
    return;
  }
  if (!wifi_good_) {
    wifi_good_ = true;
    wifi_good_since_ = now_ms;
  }
}

bool LinkPolicy::wifi_fallen(uint32_t now_ms) const {
  if (!wifi_bad_ || now_ms - wifi_bad_since_ < kSwitchMs) return false;
  return !(wifi_good_ && now_ms - wifi_good_since_ >= kSwitchMs);
}

Link LinkPolicy::next(const LinkInputs& in, uint32_t now_ms) const {
  switch (mode_) {
    case LinkMode::Wifi: return in.wifi_up ? Link::Wifi : Link::None;
    case LinkMode::Phone: return in.phone_ready ? Link::Phone : Link::None;
    case LinkMode::Auto: break;
  }
  if (in.phone_ready && wifi_fallen(now_ms) && !(phone_failed_ && in.wifi_up)) return Link::Phone;
  return in.wifi_up ? Link::Wifi : Link::None;
}

bool LinkPolicy::should_switch(Link active, const LinkInputs& in, uint32_t now_ms) const {
  if (active == Link::None || in.busy) return false;
  const Link want = next(in, now_ms);
  return want != Link::None && want != active;
}

bool ws_host_port(std::string_view url, std::string& host, uint16_t& port) {
  uint16_t fallback = 0;
  if (url.substr(0, 5) == "ws://") {
    url.remove_prefix(5);
    fallback = 80;
  } else if (url.substr(0, 6) == "wss://") {
    url.remove_prefix(6);
    fallback = 443;
  } else {
    return false;
  }
  std::string_view authority = url.substr(0, url.find_first_of("/?#"));
  if (authority.empty() || authority.front() == '[') return false;
  port = fallback;
  const size_t colon = authority.rfind(':');
  if (colon != std::string_view::npos) {
    const std::string_view digits = authority.substr(colon + 1);
    if (digits.empty() || digits.size() > 5) return false;
    uint32_t value = 0;
    for (char c : digits) {
      if (c < '0' || c > '9') return false;
      value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    if (value == 0 || value > 65535) return false;
    port = static_cast<uint16_t>(value);
    authority = authority.substr(0, colon);
  }
  if (authority.empty()) return false;
  host.assign(authority);
  return true;
}

}  // namespace hg
