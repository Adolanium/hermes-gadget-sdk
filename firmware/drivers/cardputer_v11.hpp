#pragma once
#include <atomic>
#include <cstdint>

namespace hg {
// K132-V11: 74HC138 selects a row from the bottom. Bank 0 is odd columns.
constexpr int v11_index(int row, int col) {
  return (3 - row % 4) * 14 + 2 * col + (row < 4);
}

class MatrixV11 {
 public:
  template <typename Emit>
  void update(uint64_t raw, Emit emit) {
    // Two identical samples per switch, independently of its neighbours.
    const uint64_t changed = (raw ^ stable_) & ~(raw ^ previous_);
    previous_ = raw;
    if (!changed) return;
    stable_ ^= changed;
    const auto send = [&](uint64_t mask, bool down) {
      while (mask) {
        emit(__builtin_ctzll(mask), down);
        mask &= mask - 1;
      }
    };
    constexpr uint64_t modifiers = (3ULL << 28) | (7ULL << 42);
    send(changed & ~raw, false);
    send(changed & raw & modifiers, true);
    send(changed & raw & ~modifiers, true);
  }

 private:
  uint64_t previous_ = 0, stable_ = 0;
};

// RX and TX tasks time-share GPIO43; only the owner may change its routing.
class AudioOwner {
 public:
  bool take(int id) {
    int idle = 0;
    return id != 0 && owner_.compare_exchange_strong(idle, id);
  }
  void release(int id) { owner_.compare_exchange_strong(id, 0); }

  template <typename Start>
  bool enable(int id, Start start) {
    if (!take(id)) return false;
    if (start()) return true;
    release(id);
    return false;
  }
 private:
  std::atomic<int> owner_{0};
};
}  // namespace hg
