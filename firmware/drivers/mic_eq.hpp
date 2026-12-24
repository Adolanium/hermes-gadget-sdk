// Fixed microphone correction: a short chain of biquad filters applied to mono PCM16.
// A board uses it when its enclosure colours the capture (measured, not guessed: see
// the board's report in docs/hardware-validation.md).
#pragma once
#include <cstddef>
#include <cstdint>

namespace hg {

// One biquad section, normalised so a0 = 1: y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2.
struct Biquad {
  float b0, b1, b2, a1, a2;
};

class MicEq {
 public:
  static constexpr size_t kMaxStages = 4;

  // `stages` must outlive the MicEq; more than kMaxStages are ignored.
  void set(const Biquad* stages, size_t count) {
    stages_ = stages;
    count_ = count > kMaxStages ? kMaxStages : count;
    reset();
  }
  bool active() const { return stages_ && count_; }
  void reset() {
    for (auto& s : state_) s[0] = s[1] = 0.0f;
  }

  // Filters `pcm` in place (transposed direct form II), saturating to PCM16.
  void process(int16_t* pcm, size_t frames) {
    if (!active()) return;
    for (size_t i = 0; i < frames; ++i) {
      float v = pcm[i];
      for (size_t k = 0; k < count_; ++k) {
        const Biquad& c = stages_[k];
        float* z = state_[k];
        const float y = c.b0 * v + z[0];
        z[0] = c.b1 * v - c.a1 * y + z[1];
        z[1] = c.b2 * v - c.a2 * y;
        v = y;
      }
      pcm[i] = static_cast<int16_t>(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
    }
  }

 private:
  const Biquad* stages_ = nullptr;
  size_t count_ = 0;
  float state_[kMaxStages][2] = {};
};

}  // namespace hg
