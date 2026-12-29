#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace hg {
// App task only. Keep one record per contact, even for a long stationary hold.
class TouchTrace {
 public:
  void start(uint32_t now) {
    stop();
    start_ = now;
    enabled_ = true;
  }
  void stop() {
    enabled_ = down_ = false;
    count_ = 0;
    for (auto& c : contacts_) c = {};
  }
  bool active(uint32_t now) {
    if (enabled_ && now - start_ >= 300000) stop();
    return enabled_;
  }
  void sample(uint32_t now, bool touching, int x, int y, bool title) {
    if (!active(now)) return;
    if (!down_) {
      if (!touching) return;
      contacts_[count_++ % kSize] = {now - start_, UINT32_MAX, x, y, title, 0, 1};
    } else {
      auto& c = contacts_[(count_ - 1) % kSize];
      if (touching) {
        c.drift = std::max({c.drift, std::abs(x - c.x), std::abs(y - c.y)});
        ++c.samples;
      } else {
        c.up = now - start_;
      }
    }
    down_ = touching;
  }
  std::string report(uint32_t now) {
    if (!active(now)) return "@touch off";
    std::string out = "@touch on count=" + std::to_string(count_);
    for (uint32_t i = count_ - std::min(count_, kSize); i < count_; ++i) {
      const auto& c = contacts_[i % kSize];
      out += "\ndown=" + std::to_string(c.down) + " x=" + std::to_string(c.x) + " y=" + std::to_string(c.y) +
             " title=" + std::to_string(c.title) + " drift=" + std::to_string(c.drift) +
             " samples=" + std::to_string(c.samples) + " up=" + (c.up == UINT32_MAX ? "-" : std::to_string(c.up));
    }
    return out;
  }

 private:
  static constexpr uint32_t kSize = 12;
  struct Contact {
    uint32_t down, up;
    int x, y;
    bool title;
    int drift, samples;
  } contacts_[kSize]{};
  uint32_t start_ = 0, count_ = 0;
  bool enabled_ = false, down_ = false;
};
}  // namespace hg
