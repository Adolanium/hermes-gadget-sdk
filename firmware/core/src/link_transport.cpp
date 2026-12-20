#include "hg/link_transport.hpp"

#include <utility>

namespace hg {

LinkTransport::LinkTransport(Transport& wifi, Transport& phone, LinkPolicy& policy, std::function<LinkInputs()> inputs,
                             std::function<uint32_t()> clock)
    : wifi_(wifi), phone_(phone), policy_(policy), inputs_(std::move(inputs)), clock_(std::move(clock)) {}

void LinkTransport::connect(const std::string& url, const std::string& subprotocol) {
  if (live_) ended(!opened_);  // a reconnect over a session that never opened is a failure
  const LinkPath want = policy_.next(inputs_(), clock_());
  // A Wi-Fi client that ended on its own is released only by its own next
  // connect(). Release it now when the next session goes elsewhere, so it
  // doesn't hold its memory while the phone carries the session.
  if (active_ == LinkPath::Wifi && want != LinkPath::Wifi) wifi_.close();
  active_ = want;
  if (active_ == LinkPath::None) return;
  live_ = true;
  opened_ = false;
  target().connect(url, subprotocol);
}

void LinkTransport::close() {
  if (!live_) return;
  target().close();
  ended(true);
}

void LinkTransport::close_for_reconnect() {
  if (!live_) return;
  ended(false);
  target().close_for_reconnect();
}

void LinkTransport::on_open() {
  if (!live_) return;
  opened_ = true;
  policy_.session_opened(active_);
}

void LinkTransport::on_closed() {
  if (live_) ended(true);
}

bool LinkTransport::switch_if_wanted() {
  if (!live_ || !policy_.begin_switch(active_, inputs_(), clock_())) return false;
  close_for_reconnect();
  return true;
}

void LinkTransport::ended(bool failure) {
  live_ = false;
  if (failure) policy_.session_failed(active_, clock_());
}

}  // namespace hg
