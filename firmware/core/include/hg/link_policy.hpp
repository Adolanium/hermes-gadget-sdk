// Which link carries the Hermes session: the device's own Wi-Fi, or a bonded
// phone that relays it over Bluetooth (docs/protocol.md#relay-over-bluetooth).
// Pure logic: the port feeds it events and the clock, and asks it before each
// connect and on every loop.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace hg {

enum class LinkMode : uint8_t { Auto, Wifi, Phone };
enum class LinkPath : uint8_t { None, Wifi, Phone };

const char* link_mode_name(LinkMode mode);
LinkMode parse_link_mode(std::string_view text);  // empty or unknown: Auto
const char* link_path_name(LinkPath link);

struct LinkInputs {
  bool wifi_up = false;      // joined a network and has an address
  bool phone_ready = false;  // a bonded phone is connected over Bluetooth
  bool busy = false;         // recording, a turn, playback or a held recording
  bool direct_only = false;  // token or firmware confirmation requires Wi-Fi
};

class LinkPolicy {
 public:
  // How long Wi-Fi must fail before auto uses the phone, and how long Wi-Fi must
  // reach Hermes's host again before auto goes back to it.
  static constexpr uint32_t kSwitchMs = 10000;

  void set_mode(LinkMode mode) { mode_ = mode; }
  LinkMode mode() const { return mode_; }
  LinkMode effective_mode(const LinkInputs& in) const { return in.direct_only ? LinkMode::Wifi : mode_; }

  void wifi_changed(bool up, uint32_t now_ms);
  void session_opened(LinkPath link);
  // Only a welcome accepted by the app proves the direct path works.
  void wifi_online() { probe_spent_ = wifi_bad_ = wifi_good_ = phone_failed_ = false; }
  void session_failed(LinkPath link, uint32_t now_ms);
  // While the phone carries the session: whether Hermes's host accepted a TCP connection over Wi-Fi.
  bool probe_allowed() const { return mode_ == LinkMode::Auto && !probe_spent_; }
  void wifi_probe(bool reached, uint32_t now_ms);

  LinkPath next(const LinkInputs& in, uint32_t now_ms) const;
  bool available(const LinkInputs& in, uint32_t now_ms) const { return next(in, now_ms) != LinkPath::None; }
  // Whether to end the live session on `active` so the next connect uses next().
  bool should_switch(LinkPath active, const LinkInputs& in, uint32_t now_ms) const;
  // Commit the decision just before closing the old session.
  bool begin_switch(LinkPath active, const LinkInputs& in, uint32_t now_ms);

 private:
  bool wifi_fallen(uint32_t now_ms) const;

  LinkMode mode_ = LinkMode::Auto;
  bool wifi_bad_ = false;  // Wi-Fi down, or its last attempt failed, since wifi_bad_since_
  uint32_t wifi_bad_since_ = 0;
  bool probe_spent_ = false;  // one automatic recovery until Wi-Fi disconnects or Hermes welcomes us
  bool wifi_good_ = false;  // the Wi-Fi check has succeeded since wifi_good_since_
  uint32_t wifi_good_since_ = 0;
  bool phone_failed_ = false;  // the last phone attempt failed; try Wi-Fi once before it again
};

// "ws://host:port/path" or "wss://host/path": the host and port (80 or 443 when
// absent). False for any other scheme, an empty host, a bad port or an IPv6 literal.
bool ws_host_port(std::string_view url, std::string& host, uint16_t& port);

}  // namespace hg
