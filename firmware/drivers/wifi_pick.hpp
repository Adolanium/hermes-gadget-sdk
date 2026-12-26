// Which saved Wi-Fi network to try next, apart from ESP-IDF so it can be tested
// on the host (firmware/esp32/main/port_wifi.cpp). The saved list is in the order
// the user set (hg::WifiNetworks).
//
// With several networks saved, the port scans before every attempt and choose()
// picks the first one in the list that the scan saw, however weak its signal. A
// network the scan did not see is not tried while another saved one is in range.
// One that failed kTries times in range is passed over while another is there.
// When the scan sees no saved network (hidden, or just missed), each is tried in
// turn, with a scan in between. A single saved network is joined without a scan.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hg {

class WifiPick {
 public:
  static constexpr unsigned kTries = 2;
  static constexpr size_t kNone = static_cast<size_t>(-1);
  struct Seen {
    std::string_view ssid;
    int8_t rssi;
  };

  // A new list of `count` networks; `current` is the one the device is on or
  // joining, kNone when that isn't in the list.
  void reset(size_t count, size_t current = kNone) {
    failures_.assign(count, 0);
    current_ = current < count ? current : kNone;
    turn_ = 0;
  }
  size_t current() const { return current_; }
  void connected() {
    failures_.assign(failures_.size(), 0);
    turn_ = 0;
  }
  // An attempt on the current network failed. A lost link isn't one.
  void failed() {
    if (current_ < failures_.size()) ++failures_[current_];
  }
  // Scan before the next attempt.
  bool should_scan() const { return failures_.size() > 1; }

  // After a scan: the index of the saved network to try next (it becomes current),
  // or kNone when `saved` isn't the list reset() was told about.
  size_t choose(const std::vector<std::string>& saved, const std::vector<Seen>& seen) {
    if (saved.size() != failures_.size() || saved.empty()) return kNone;
    std::vector<bool> in_range(saved.size(), false);
    bool any = false;
    for (size_t i = 0; i < saved.size(); ++i) {
      for (const auto& s : seen) in_range[i] = in_range[i] || saved[i] == s.ssid;
      any = any || in_range[i];
      if (!in_range[i]) failures_[i] = 0;  // it was out of range, not refusing
    }
    if (!any) {
      current_ = turn_ % saved.size();
      turn_ = current_ + 1;
      return current_;
    }
    for (int pass = 0; pass < 2; ++pass) {
      for (size_t i = 0; i < saved.size(); ++i)
        if (in_range[i] && failures_[i] < kTries) return current_ = i;
      failures_.assign(failures_.size(), 0);  // every one in range has failed: start them over
    }
    return kNone;  // not reached
  }

 private:
  std::vector<unsigned> failures_;
  size_t current_ = kNone;
  size_t turn_ = 0;  // the next network to try when none is in sight
};

}  // namespace hg
