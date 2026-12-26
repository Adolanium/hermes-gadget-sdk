// Why the last try to join each network failed, for `diag` and `wifi list`, apart from
// ESP-IDF so it can be tested on the host (firmware/esp32/main/port_wifi.cpp). In RAM
// only. A quick join (wifi_fast.hpp) that fails isn't one: a normal join follows at once.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "link_diag.hpp"

namespace hg {

class WifiFails {
 public:
  static constexpr size_t kMax = 5;  // as many as there are saved networks
  struct Fail {
    std::string ssid, why;
    uint32_t at;
  };

  void failed(const std::string& ssid, const std::string& why, uint32_t now) {
    joined(ssid);
    if (list_.size() >= kMax) list_.erase(list_.begin());
    list_.push_back({ssid, why, now});
  }
  void joined(std::string_view ssid) {
    for (size_t i = 0; i < list_.size(); ++i)
      if (list_[i].ssid == ssid) return void(list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(i)));
  }
  const Fail* of(std::string_view ssid) const {
    for (const auto& f : list_)
      if (f.ssid == ssid) return &f;
    return nullptr;
  }

  // "reason 202 auth failed", as the log has it.
  static std::string reason(int code) {
    const char* name = link::wifi_reason_name(code);
    return "reason " + std::to_string(code) + (name ? std::string(" ") + name : std::string());
  }

 private:
  std::vector<Fail> list_;  // oldest first
};

}  // namespace hg
