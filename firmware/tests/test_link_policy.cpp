// Which link carries the Hermes session: Wi-Fi or a phone relay.
#include <string>

#include "check.hpp"
#include "hg/link_policy.hpp"

using hg::LinkPath;
using hg::LinkInputs;
using hg::LinkMode;
using hg::LinkPolicy;

namespace {
LinkInputs in(bool wifi, bool phone, bool busy = false) {
  LinkInputs i;
  i.wifi_up = wifi;
  i.phone_ready = phone;
  i.busy = busy;
  return i;
}
}  // namespace

TEST("link: wifi mode uses Wi-Fi only") {
  LinkPolicy p;
  p.set_mode(LinkMode::Wifi);
  CHECK(p.next(in(true, true), 0) == LinkPath::Wifi);
  CHECK(p.next(in(false, true), 60000) == LinkPath::None);
  CHECK(!p.available(in(false, true), 60000));
}

TEST("link: phone mode uses the phone only") {
  LinkPolicy p;
  p.set_mode(LinkMode::Phone);
  CHECK(p.next(in(true, true), 0) == LinkPath::Phone);
  CHECK(p.next(in(true, false), 0) == LinkPath::None);
}

TEST("link: direct-only sessions override a saved phone preference without changing it") {
  LinkPolicy p;
  p.set_mode(LinkMode::Phone);
  auto state = in(true, true);
  state.direct_only = true;
  CHECK(p.effective_mode(state) == LinkMode::Wifi);
  CHECK(p.next(state, 0) == LinkPath::Wifi);
  CHECK(!p.should_switch(LinkPath::Wifi, state, 0));
  state.wifi_up = false;
  CHECK(!p.available(state, 60000));
  state.phone_ready = false;
  state.wifi_up = true;
  CHECK(p.next(state, 60000) == LinkPath::Wifi);
  state.direct_only = false;
  CHECK(p.effective_mode(state) == LinkMode::Phone);
  CHECK(!p.available(state, 60000));
  state.phone_ready = true;
  CHECK(p.next(state, 60000) == LinkPath::Phone);
}

TEST("link: auto starts on Wi-Fi even with a phone connected") {
  LinkPolicy p;
  CHECK(p.mode() == LinkMode::Auto);
  CHECK(p.next(in(true, true), 0) == LinkPath::Wifi);
}

TEST("link: auto moves to the phone only after Wi-Fi has failed for 10 s") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 1000);
  CHECK(p.next(in(true, true), 10999) == LinkPath::Wifi);
  CHECK(p.next(in(true, true), 11000) == LinkPath::Phone);
  CHECK(p.next(in(true, false), 11000) == LinkPath::Wifi);  // no phone: keep trying Wi-Fi
}

TEST("link: auto with Wi-Fi down waits 10 s, then uses a connected phone") {
  LinkPolicy p;
  p.wifi_changed(false, 5000);
  CHECK(p.next(in(false, true), 14999) == LinkPath::None);
  CHECK(!p.available(in(false, true), 14999));
  CHECK(p.next(in(false, true), 15000) == LinkPath::Phone);
  CHECK(p.next(in(false, false), 15000) == LinkPath::None);
}

TEST("link: auto returns to Wi-Fi once Hermes's host has answered over Wi-Fi for 10 s") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  CHECK(p.should_switch(LinkPath::Wifi, in(true, true), 10000));  // a live Wi-Fi attempt gives way to the phone
  p.session_opened(LinkPath::Phone);
  CHECK(!p.should_switch(LinkPath::Phone, in(true, true), 20000));
  p.wifi_probe(true, 20000);
  CHECK(!p.should_switch(LinkPath::Phone, in(true, true), 29999));
  CHECK(p.should_switch(LinkPath::Phone, in(true, true), 30000));
  p.wifi_probe(false, 30000);  // a failed check restarts the 10 s
  CHECK(!p.should_switch(LinkPath::Phone, in(true, true), 35000));
}

TEST("link: never switches while busy") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  CHECK(!p.should_switch(LinkPath::Wifi, in(true, true, true), 60000));
  CHECK(p.should_switch(LinkPath::Wifi, in(true, true, false), 60000));
  CHECK(!p.should_switch(LinkPath::None, in(true, true, false), 60000));
}

TEST("link: after a failed phone attempt with Wi-Fi up, auto tries Wi-Fi, then the phone again") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  CHECK(p.next(in(true, true), 10000) == LinkPath::Phone);
  p.session_failed(LinkPath::Phone, 10000);
  CHECK(p.next(in(true, true), 11000) == LinkPath::Wifi);
  p.session_failed(LinkPath::Wifi, 12000);
  CHECK(p.next(in(true, true), 12000) == LinkPath::Phone);
  p.session_failed(LinkPath::Phone, 13000);
  CHECK(p.next(in(false, true), 13000) == LinkPath::Phone);  // Wi-Fi down: keep at the phone
}

TEST("link: a mode change makes the live link switch") {
  LinkPolicy p;
  CHECK(!p.should_switch(LinkPath::Wifi, in(true, true), 0));
  p.set_mode(LinkMode::Phone);
  CHECK(p.should_switch(LinkPath::Wifi, in(true, true), 0));
  p.set_mode(LinkMode::Wifi);
  CHECK(p.should_switch(LinkPath::Phone, in(true, true), 0));
}

TEST("link: mode names parse and print") {
  CHECK(hg::parse_link_mode("phone") == LinkMode::Phone);
  CHECK(hg::parse_link_mode("wifi") == LinkMode::Wifi);
  CHECK(hg::parse_link_mode("auto") == LinkMode::Auto);
  CHECK(hg::parse_link_mode("") == LinkMode::Auto);
  CHECK(hg::parse_link_mode("bluetooth") == LinkMode::Auto);
  CHECK_EQ(std::string(hg::link_mode_name(LinkMode::Phone)), std::string("phone"));
  CHECK_EQ(std::string(hg::link_path_name(LinkPath::None)), std::string("none"));
}

TEST("link: ws_host_port reads the host and port of a server URL") {
  std::string host;
  uint16_t port = 0;
  CHECK(hg::ws_host_port("ws://10.0.1.162:8765/gadget", host, port));
  CHECK_EQ(host, std::string("10.0.1.162"));
  CHECK_EQ(port, uint16_t(8765));
  CHECK(hg::ws_host_port("wss://hermes.example.com/gadget", host, port));
  CHECK_EQ(host, std::string("hermes.example.com"));
  CHECK_EQ(port, uint16_t(443));
  CHECK(hg::ws_host_port("ws://hermes.local", host, port));
  CHECK_EQ(port, uint16_t(80));
  CHECK(!hg::ws_host_port("http://hermes.local/", host, port));
  CHECK(!hg::ws_host_port("ws://:8765/", host, port));
  CHECK(!hg::ws_host_port("ws://host:99999/", host, port));
  CHECK(!hg::ws_host_port("ws://[::1]:8765/", host, port));
}

TEST("link: a Wi-Fi session that fails after the check succeeded goes back to the phone after 10 s") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  p.session_opened(LinkPath::Phone);
  p.wifi_probe(true, 20000);
  CHECK(p.next(in(true, true), 30000) == LinkPath::Wifi);  // the check has held 10 s: back to Wi-Fi
  p.session_failed(LinkPath::Wifi, 31000);  // reachable, but the Wi-Fi session itself failed
  CHECK(p.next(in(true, true), 40999) == LinkPath::Wifi);
  CHECK(p.next(in(true, true), 41000) == LinkPath::Phone);
}

TEST("link: a new association invalidates evidence and spent trials even without a down event") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  p.wifi_probe(true, 10000);
  p.wifi_changed(true, 19999);
  CHECK(!p.should_switch(LinkPath::Phone, in(true, true), 20000));
  p.wifi_probe(true, 20000);
  CHECK(p.begin_switch(LinkPath::Phone, in(true, true), 30000));
  p.session_failed(LinkPath::Wifi, 30001);
  CHECK(!p.probe_allowed());
  p.wifi_changed(true, 40001);
  CHECK(p.probe_allowed());
  CHECK(!p.should_switch(LinkPath::Phone, in(true, true), 40001));
}

TEST("link: a Wi-Fi retry after a phone failure keeps Wi-Fi until Hermes welcomes it") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  CHECK(p.next(in(true, true), 10000) == LinkPath::Phone);
  p.session_failed(LinkPath::Phone, 10000);
  CHECK(p.next(in(true, true), 11000) == LinkPath::Wifi);
  p.session_opened(LinkPath::Wifi);  // the WebSocket upgrade, before Hermes's welcome
  CHECK(p.next(in(true, true), 12000) == LinkPath::Wifi);
  CHECK(!p.should_switch(LinkPath::Wifi, in(true, true), 12000));
  p.wifi_online();  // the welcome
  CHECK(p.next(in(true, true), 60000) == LinkPath::Wifi);
  p.session_failed(LinkPath::Wifi, 61000);  // a later Wi-Fi failure can still go back to the phone
  CHECK(p.next(in(true, true), 71000) == LinkPath::Phone);
}

TEST("link: a retry that fails before its welcome lets auto try the phone again") {
  LinkPolicy p;
  p.session_failed(LinkPath::Wifi, 0);
  p.session_failed(LinkPath::Phone, 10000);
  p.session_opened(LinkPath::Wifi);
  p.session_failed(LinkPath::Wifi, 12000);
  CHECK(p.next(in(true, true), 12000) == LinkPath::Phone);  // the failure interval kept aging
}
