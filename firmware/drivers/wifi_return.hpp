// When a connected device looks for another saved Wi-Fi network, apart from
// ESP-IDF so it can be tested on the host (firmware/esp32/main/port_wifi.cpp).
// Which one it then joins is WifiPick's choice (wifi_pick.hpp).
#pragma once
#include <cstdint>

namespace hg {

// Going back to a network higher in the user's order, while on a lower one. A scan
// costs about 0.1 mAh, so on battery there is one a minute after the device was last
// used and none while it lies unused. Plugged in there is one every five minutes,
// also not within a minute of a use: the move drops the connection for a moment.
class WifiReturn {
 public:
  static constexpr uint32_t kEveryMs = 5 * 60 * 1000;
  static constexpr uint32_t kAfterUseMs = 60 * 1000;

  // Joined a network, or just looked.
  void looked(uint32_t now) { looked_at_ = now; }
  // `used_at`: when the device was last used.
  bool due(uint32_t now, bool on_battery, uint32_t used_at) const {
    if (now - looked_at_ < kEveryMs || now - used_at < kAfterUseMs) return false;
    return !on_battery || static_cast<int32_t>(used_at - looked_at_) > 0;
  }

 private:
  uint32_t looked_at_ = 0;
};

// A network that gives an address but no way to Hermes: a login page, no internet.
// After kLeaveMs the device looks for another saved network. A network that reached
// Hermes once is never left for this: then Hermes is down, not the network.
class WifiReach {
 public:
  static constexpr uint32_t kLeaveMs = 2 * 60 * 1000;
  static constexpr uint32_t kAgainMs = 30 * 60 * 1000;  // nothing else was in range
  static constexpr uint32_t kSayMs = 15 * 1000;         // Hermes usually answers within this

  void joined(uint32_t now) {
    since_ = seen_ = now;
    wait_ = kLeaveMs;
    reached_ = alone_ = false;
  }
  // Every tick. `reached`: Hermes answered over this network. `paused`: something runs that a
  // change of network would end, or the session doesn't go over Wi-Fi; that time doesn't count.
  void tick(uint32_t now, bool reached, bool paused) {
    if (reached) reached_ = true;
    if (paused) since_ += now - seen_;
    seen_ = now;
  }
  bool due(uint32_t now) const { return !reached_ && now - since_ >= wait_; }
  // Looked, and no other saved network was usable.
  void alone(uint32_t now) {
    since_ = now;
    wait_ = kAgainMs;
    alone_ = true;
  }
  bool again() const { return alone_; }
  // The look couldn't choose (something else was going on, or the scan failed): soon again.
  void later(uint32_t now) { since_ = now - wait_ + kSayMs; }
  // For the screen: kQuiet (nothing to say), kAlone, or the seconds until the device looks.
  static constexpr int kQuiet = -1, kAlone = 0;
  int says(uint32_t now) const {
    if (reached_) return kQuiet;
    if (alone_) return kAlone;
    const uint32_t gone = now - since_;
    if (gone < kSayMs) return kQuiet;
    return gone >= wait_ ? 1 : static_cast<int>((wait_ - gone + 999) / 1000);
  }

 private:
  uint32_t since_ = 0, seen_ = 0, wait_ = kLeaveMs;
  bool reached_ = false, alone_ = false;
};

}  // namespace hg
