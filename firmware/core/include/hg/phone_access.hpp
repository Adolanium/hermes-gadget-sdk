// Phone commands cross two queues. A reused BLE connection handle must never
// make an old command current. Generation zero belongs to the USB console.
#pragma once

#include <atomic>
#include <cstdint>

namespace hg {

// A failed persistent delete can leave NimBLE's RAM index empty while flash
// still holds a key. Only a reboot reloads that index. A delayed host callback
// must never replace a timeout with success.
class BondErase {
 public:
  void begin() { set_unless_failed(State::Pending); }
  void confirm() { set_unless_failed(State::Cleared); }
  void fail() { state_ = State::Failed; }
  bool failed() const { return state_ == State::Failed; }
  bool cleared() const { return state_ == State::Cleared; }

 private:
  enum class State { Pending, Cleared, Failed };
  void set_unless_failed(State next) {
    State previous = state_.load();
    while (previous != State::Failed && !state_.compare_exchange_weak(previous, next)) {}
  }
  std::atomic<State> state_{State::Pending};
};

class PhoneAccess {
 public:
  // The host task is the only writer of the connection generation.
  void connection_changed() {
    uint32_t next = generation() + 1;
    generation_ = next ? next : 1;
  }
  uint32_t generation() const { return generation_.load(); }
  bool current(uint32_t ticket) const { return ticket && ticket == generation(); }
  bool allows(uint32_t ticket) const { return current(ticket) && !revoked_; }
  // Only the app opens and closes windows. The host snapshots the window
  // when it generates the passkey, independently of the BLE connection.
  void open_window() {
    if (++serial_ == 0) ++serial_;
    window_ = serial_;
  }
  bool close_window() { return window_.exchange(0) != 0; }
  uint32_t window() const { return window_.load(); }
  bool accepts_result(uint32_t id) const { return id && id == window() && !revoked_; }
  void revoke() {
    revoked_ = true;
    const auto id = window_.exchange(0);
    if (id) interrupted_ = id;
  }
  // App task only. Revocation invalidates queued commands and passkeys,
  // but the matching screen still needs a terminal failure, even if the
  // event queue was full. Never apply it to a later pairing attempt.
  bool take_interruption() {
    const auto id = interrupted_.exchange(0);
    return id && id == serial_;
  }
  bool revoked() const { return revoked_; }
  // Only after the store was cleared and the old connection is gone.
  void resume_pairing() { revoked_ = false; }

 private:
  uint32_t serial_ = 0;
  std::atomic<uint32_t> window_{0}, interrupted_{0};
  std::atomic<uint32_t> generation_{1};
  std::atomic<bool> revoked_{false};
};

}  // namespace hg
