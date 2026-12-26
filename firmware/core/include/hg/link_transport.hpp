// The app's transport on a board with the phone relay: each session goes over
// Wi-Fi or the phone, as LinkPolicy says, and the result goes back to the policy.
#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "hg/hal.hpp"
#include "hg/link_policy.hpp"

namespace hg {

class LinkTransport final : public Transport {
 public:
  LinkTransport(Transport& wifi, Transport& phone, LinkPolicy& policy, std::function<LinkInputs()> inputs,
                std::function<uint32_t()> clock);

  void connect(const std::string& url, const std::string& subprotocol) override;
  // Only over Wi-Fi: the phone opens its own connection and never gets the token.
  void set_cf_access(const std::string& id, const std::string& secret) override { wifi_.set_cf_access(id, secret); }
  bool send_text(std::string_view text) override { return live_ && target().send_text(text); }
  bool send_binary(const uint8_t* data, size_t len) override { return live_ && target().send_binary(data, len); }
  void close() override;
  void close_for_reconnect() override;
  bool relayed() const override { return active_ == LinkPath::Phone; }

  // From the port: the active transport's session opened, or ended.
  void on_open();
  void on_closed();
  // Ends the live session when the policy wants the other link. True when it
  // did; the port then tells the app the session closed.
  bool switch_if_wanted();

  LinkPath active() const { return active_; }
  bool live() const { return live_; }
  bool opened() const { return live_ && opened_; }

 private:
  Transport& target() { return active_ == LinkPath::Phone ? phone_ : wifi_; }
  void ended(bool failure);

  Transport& wifi_;
  Transport& phone_;
  LinkPolicy& policy_;
  std::function<LinkInputs()> inputs_;
  std::function<uint32_t()> clock_;
  LinkPath active_ = LinkPath::None;
  bool live_ = false;
  bool opened_ = false;
};

}  // namespace hg
