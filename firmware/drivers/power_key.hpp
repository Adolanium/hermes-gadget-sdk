// A power key polled on a GPIO, apart from ESP-IDF so it can be tested on the host
// (LatchPower in firmware/esp32/main/port_latch_power.cpp reads the pin).
#pragma once
#include <cstdint>

namespace hg {

class PowerKey {
 public:
  static constexpr int64_t kHoldMs = 2500;
  // Press: released before kHoldMs. Hold: reached it, reported once; its release is nothing.
  // Resume: the first Press after a Hold the device outlived, on USB power.
  enum class Event : uint8_t { None, Press, Hold, Resume };

  Event poll(bool down, int64_t now_ms) {
    if (!polled_) {
      // Already down: the press that switched the board on, not a command. Ignored until released.
      polled_ = true;
      from_boot_ = down;
    }
    if (from_boot_) {
      from_boot_ = down;
      return Event::None;
    }
    if (down && !down_) {
      down_ = true;
      held_ = false;
      since_ms_ = now_ms;
    } else if (down && !held_ && now_ms - since_ms_ >= kHoldMs) {
      held_ = outlived_hold_ = true;
      return Event::Hold;
    } else if (!down && down_) {
      down_ = false;
      if (held_) return Event::None;
      const bool resume = outlived_hold_;
      outlived_hold_ = false;
      return resume ? Event::Resume : Event::Press;
    }
    return Event::None;
  }

 private:
  bool polled_ = false, from_boot_ = false;
  bool down_ = false, held_ = false, outlived_hold_ = false;
  int64_t since_ms_ = 0;
};

}  // namespace hg
