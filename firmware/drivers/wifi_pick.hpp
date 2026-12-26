// Which saved Wi-Fi network to try next, apart from ESP-IDF so it can be tested
// on the host (firmware/esp32/main/port_wifi.cpp). The saved list is in the order
// the user set (hg::WifiNetworks).
//
// With several networks saved, the port scans before every attempt and choose()
// picks the first one in the list that the scan saw, however weak its signal. A
// network the scan did not see is not tried while another saved one is in range.
// When the scan sees no saved network (hidden, or just missed), each is tried in
// turn, with a scan in between. A single saved network is joined without a scan.
//
// A network that failed kTries times in range, or that doesn't lead to Hermes, is
// passed over while another one is there: for an hour, or until a scan no longer
// sees it. When every one in range is passed over, they all get another chance.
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
  static constexpr uint32_t kPassOverMs = 60 * 60 * 1000;
  // Leaving a working network for a better one needs a signal that will hold.
  static constexpr int8_t kNearDbm = -75;
  static constexpr size_t kNone = static_cast<size_t>(-1);
  struct Seen {
    std::string_view ssid;
    int8_t rssi;
  };

  // A new list of `count` networks; `current` is the one the device is on or
  // joining, kNone when that isn't in the list.
  void reset(size_t count, size_t current = kNone) {
    states_.assign(count, State{});
    current_ = current < count ? current : kNone;
    turn_ = 0;
  }
  size_t current() const { return current_; }
  void connected() {
    if (current_ < states_.size()) states_[current_] = State{};
    turn_ = 0;
  }
  // An attempt on the current network failed. A lost link isn't one.
  void failed(uint32_t now) {
    if (current_ < states_.size() && ++states_[current_].failures >= kTries) pass_over(now);
  }
  // The current network is no use: another one goes first for a while.
  void pass_over(uint32_t now) {
    if (current_ < states_.size()) states_[current_] = State{0, true, now};
  }
  bool passed_over(size_t index, uint32_t now) const {
    return states_.size() > 1 && index < states_.size() && states_[index].passed && now - states_[index].since < kPassOverMs;
  }
  // Scan before the next attempt.
  bool should_scan() const { return states_.size() > 1; }

  // After a scan: the index of the saved network to try next (it becomes current),
  // or kNone when `saved` isn't the list reset() was told about.
  size_t choose(const std::vector<std::string>& saved, const std::vector<Seen>& seen, uint32_t now) {
    if (saved.size() != states_.size() || saved.empty()) return kNone;
    const std::vector<int> best = note(saved, seen);
    bool any = false;
    for (int rssi : best) any = any || rssi != kUnseen;
    if (!any) {
      current_ = turn_ % saved.size();
      turn_ = current_ + 1;
      return current_;
    }
    for (int pass = 0; pass < 2; ++pass) {
      for (size_t i = 0; i < saved.size(); ++i)
        if (best[i] != kUnseen && !passed_over(i, now)) return current_ = i;
      states_.assign(states_.size(), State{});
    }
    return kNone;  // not reached
  }

  // After a scan while connected: a usable network before the current one, near enough
  // to move to, or kNone. The current one stays current until take().
  size_t better(const std::vector<std::string>& saved, const std::vector<Seen>& seen, uint32_t now) {
    if (saved.size() != states_.size() || current_ >= saved.size()) return kNone;
    const std::vector<int> best = note(saved, seen);
    for (size_t i = 0; i < current_; ++i)
      if (best[i] >= kNearDbm && !passed_over(i, now)) return i;
    return kNone;
  }
  // After a scan while connected: the first usable network that isn't the current one, or kNone.
  // `again`: an earlier look found none, so one that is passed over gets another chance.
  size_t other(const std::vector<std::string>& saved, const std::vector<Seen>& seen, uint32_t now,
               bool again = false) {
    if (saved.size() != states_.size()) return kNone;
    const std::vector<int> best = note(saved, seen);
    for (int pass = 0; pass < (again ? 2 : 1); ++pass)
      for (size_t i = 0; i < saved.size(); ++i)
        if (i != current_ && best[i] != kUnseen && (pass || !passed_over(i, now))) return i;
    return kNone;
  }
  // The user asks for this network: it becomes current and is no longer passed over.
  void ask(size_t index) {
    take(index);
    if (current_ < states_.size()) states_[current_] = State{};
  }
  void take(size_t index) { current_ = index < states_.size() ? index : kNone; }

 private:
  static constexpr int kUnseen = -1000;
  struct State {
    unsigned failures = 0;
    bool passed = false;
    uint32_t since = 0;
  };

  // Each saved network's best signal. One that is out of range starts afresh when it is back.
  std::vector<int> note(const std::vector<std::string>& saved, const std::vector<Seen>& seen) {
    std::vector<int> best(saved.size(), kUnseen);
    for (size_t i = 0; i < saved.size(); ++i) {
      for (const auto& s : seen)
        if (saved[i] == s.ssid && s.rssi > best[i]) best[i] = s.rssi;
      if (best[i] == kUnseen && i != current_) states_[i] = State{};
    }
    return best;
  }

  std::vector<State> states_;
  size_t current_ = kNone;
  size_t turn_ = 0;  // the next network to try when none is in sight
};

}  // namespace hg
