// Forwards each Hermes session to Wi-Fi or the phone relay, as the policy says.
#include <string>

#include "check.hpp"
#include "hg/link_transport.hpp"

namespace {

struct FakeTransport : hg::Transport {
  int connects = 0, closes = 0, texts = 0;
  std::string url;
  void connect(const std::string& u, const std::string&) override {
    ++connects;
    url = u;
  }
  bool send_text(std::string_view) override {
    ++texts;
    return true;
  }
  bool send_binary(const uint8_t*, size_t) override { return true; }
  void close() override { ++closes; }
};

struct Rig {
  FakeTransport wifi, phone;
  hg::LinkPolicy policy;
  hg::LinkInputs inputs;
  uint32_t now = 0;
  hg::LinkTransport link{wifi, phone, policy, [this] { return inputs; }, [this] { return now; }};
  Rig() {
    inputs.wifi_up = true;
    inputs.phone_ready = true;
  }
};

}  // namespace

TEST("link transport: connects over Wi-Fi first and forwards sends there") {
  Rig r;
  r.link.connect("ws://h:1/g", "hermes-gadget.v1");
  CHECK(r.link.active() == hg::LinkPath::Wifi);
  CHECK(r.link.live());
  CHECK_EQ(r.wifi.connects, 1);
  CHECK(r.link.send_text("x"));
  CHECK_EQ(r.wifi.texts, 1);
  CHECK_EQ(r.phone.texts, 0);
}

TEST("link transport: a failed Wi-Fi session sends the next connect to the phone after 10 s") {
  Rig r;
  r.link.connect("ws://h:1/g", "p");
  r.link.close();  // the app gave up: connect timeout
  CHECK(!r.link.live());
  r.now = 10000;
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.active() == hg::LinkPath::Phone);
  CHECK_EQ(r.phone.connects, 1);
  CHECK_EQ(r.phone.url, std::string("ws://h:1/g"));
  CHECK(r.link.relayed());
}

TEST("link transport: an opened session isn't counted as a failure until it ends") {
  Rig r;
  r.link.connect("ws://h:1/g", "p");
  r.link.on_open();
  r.now = 60000;
  r.link.connect("ws://h:1/g", "p");  // a reconnect after a clean session stays on Wi-Fi
  CHECK(r.link.active() == hg::LinkPath::Wifi);
  r.link.on_closed();
  r.now = 70000;
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.active() == hg::LinkPath::Phone);
}

TEST("link transport: switch_if_wanted closes the live link without counting it as a failure") {
  Rig r;
  r.link.connect("ws://h:1/g", "p");
  r.link.on_open();
  CHECK(!r.link.switch_if_wanted());
  r.policy.set_mode(hg::LinkMode::Phone);
  CHECK(r.link.switch_if_wanted());
  CHECK_EQ(r.wifi.closes, 1);
  CHECK(!r.link.live());
  r.policy.set_mode(hg::LinkMode::Auto);
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.active() == hg::LinkPath::Wifi);  // the switch didn't mark Wi-Fi bad
}

TEST("link transport: no switch while busy") {
  Rig r;
  r.link.connect("ws://h:1/g", "p");
  r.policy.set_mode(hg::LinkMode::Phone);
  r.inputs.busy = true;
  CHECK(!r.link.switch_if_wanted());
}

TEST("link transport: a disappearing phone never starts a Wi-Fi session in phone mode") {
  Rig r;
  r.policy.set_mode(hg::LinkMode::Phone);
  r.inputs.phone_ready = false;
  r.link.connect("ws://h:1/g", "p");
  CHECK(!r.link.live());
  CHECK(r.link.active() == hg::LinkPath::None);
  CHECK(!r.link.send_text("x"));
  CHECK(!r.link.send_binary(nullptr, 0));
  r.link.close();
  CHECK_EQ(r.wifi.connects, 0);
  CHECK_EQ(r.wifi.texts, 0);
  CHECK_EQ(r.wifi.closes, 0);
  r.inputs.phone_ready = true;
  r.link.connect("ws://h:1/g", "p");
  CHECK_EQ(r.phone.connects, 1);
}

namespace {
void open_phone(Rig& r) {
  r.policy.session_failed(hg::LinkPath::Wifi, 0);
  r.now = 10000;
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.active() == hg::LinkPath::Phone);
  r.link.on_open();
}
}  // namespace

TEST("link transport: stopping the probe after a recovery switch still tries Wi-Fi") {
  Rig r;
  open_phone(r);
  r.policy.wifi_probe(true, r.now);
  r.now += 10000;
  CHECK(r.link.switch_if_wanted());
  r.policy.wifi_probe(false, r.now);  // the port disarms in the same loop
  r.now += 1000;  // the app's delayed reconnect
  r.link.connect("ws://h:1/g", "p");
  CHECK_EQ(r.wifi.connects, 1);
  CHECK(!r.link.switch_if_wanted());  // give the new connection a chance to open
  r.link.close();  // the recovered path itself times out
  r.now += 10000;
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.active() == hg::LinkPath::Phone);
}

TEST("link transport: a busy pause still needs a fresh recovery interval") {
  Rig r;
  open_phone(r);
  r.policy.wifi_probe(true, r.now);
  r.inputs.busy = true;
  r.now += 10000;
  CHECK(!r.link.switch_if_wanted());
  r.policy.wifi_probe(false, r.now);
  r.inputs.busy = false;
  r.policy.wifi_probe(true, r.now);
  r.now += 9999;
  CHECK(!r.link.switch_if_wanted());
  ++r.now;
  CHECK(r.link.switch_if_wanted());
}

TEST("link transport: manual reconnect keeps the phone but a peer failure tries Wi-Fi") {
  Rig r;
  open_phone(r);
  r.link.close_for_reconnect();
  r.link.on_closed();  // a late close event
  r.link.connect("ws://h:1/g", "p");
  CHECK_EQ(r.phone.connects, 2);
  r.link.on_open();
  r.link.on_closed();
  r.link.connect("ws://h:1/g", "p");
  CHECK_EQ(r.wifi.connects, 1);
}

TEST("link transport: a blocked Wi-Fi upgrade cannot repeatedly displace the phone") {
  Rig r;
  open_phone(r);
  CHECK(r.link.opened());
  r.policy.wifi_probe(true, r.now);
  r.now += 10000;
  CHECK(r.link.switch_if_wanted());
  CHECK(!r.link.opened());
  r.link.connect("ws://h:1/g", "p");
  CHECK(!r.link.opened());
  r.link.on_closed();  // TCP worked, but the WebSocket upgrade failed
  r.now += 10000;
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.relayed());
  r.link.on_open();
  CHECK(!r.policy.probe_allowed());
  for (int i = 0; i < 3; ++i) {
    r.policy.wifi_probe(true, r.now);  // even a late positive result cannot switch
    r.now += 10000;
    CHECK(!r.link.switch_if_wanted());
  }
  CHECK_EQ(r.phone.closes, 1);
  r.policy.wifi_changed(false, r.now);
  r.policy.wifi_changed(true, r.now);
  CHECK(r.policy.probe_allowed());
  r.policy.wifi_probe(true, r.now);
  CHECK(!r.link.switch_if_wanted());
  r.now += 10000;
  CHECK(r.link.switch_if_wanted());
}

TEST("link transport: a real Wi-Fi session rearms future automatic recovery") {
  Rig r;
  open_phone(r);
  r.policy.wifi_probe(true, r.now);
  r.now += 10000;
  CHECK(r.link.switch_if_wanted());
  r.link.connect("ws://h:1/g", "p");
  CHECK(!r.policy.probe_allowed());
  r.link.on_open();
  CHECK(r.link.opened());
  CHECK(!r.policy.probe_allowed());
  r.policy.wifi_online();  // App accepted welcome
  CHECK(r.policy.probe_allowed());
}

TEST("link transport: a WebSocket upgrade without a Hermes welcome keeps the relay protected") {
  Rig r;
  open_phone(r);
  r.policy.wifi_probe(true, r.now);
  r.now += 10000;
  CHECK(r.link.switch_if_wanted());
  r.link.connect("ws://h:1/g", "p");
  r.link.on_open();
  r.now += 20000;
  r.link.close();  // App timed out in Handshake
  r.now += 2000;
  r.link.connect("ws://h:1/g", "p");
  r.link.on_open();  // another upgrade, still no welcome
  r.now += 8000;
  r.link.close();
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.relayed());
  r.link.on_open();
  CHECK(!r.policy.probe_allowed());
  r.policy.wifi_probe(true, r.now);
  r.now += 10000;
  CHECK(!r.link.switch_if_wanted());
  CHECK_EQ(r.phone.closes, 1);
}

TEST("link transport: a Wi-Fi session that ended on its own is released when the next one goes to the phone") {
  Rig r;
  r.link.connect("ws://h:1/g", "p");
  r.link.on_closed();  // the client reported a disconnect; nothing has closed it
  CHECK_EQ(r.wifi.closes, 0);
  r.now = 10000;
  r.link.connect("ws://h:1/g", "p");
  CHECK(r.link.active() == hg::LinkPath::Phone);
  CHECK_EQ(r.wifi.closes, 1);
  CHECK_EQ(r.phone.closes, 0);
  r.link.on_closed();
  r.now = 11000;
  r.link.connect("ws://h:1/g", "p");  // back to Wi-Fi: its own connect releases the old client
  CHECK(r.link.active() == hg::LinkPath::Wifi);
  CHECK_EQ(r.wifi.closes, 1);
}
