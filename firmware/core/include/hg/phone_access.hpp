// Phone commands cross two queues. A reused BLE connection handle must never
// make an old command current. Generation zero belongs to the USB console.
#pragma once

#include <atomic>
#include <cstdint>

namespace hg {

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
  void revoke() { revoked_ = true; }
  bool revoked() const { return revoked_; }
  // Only after the store was cleared and the old connection is gone.
  void resume_pairing() { revoked_ = false; }

 private:
  std::atomic<uint32_t> generation_{1};
  std::atomic<bool> revoked_{false};
};

}  // namespace hg
