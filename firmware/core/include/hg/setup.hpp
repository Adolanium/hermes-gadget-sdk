#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace hg {

class WifiNetworks;

// Fixed-size payload copied through the port's event queue after validation.
struct WifiCredentials {
  char ssid[33] = {};  // the network to join before saving; empty with a list: save without joining
  char password[65] = {};
  char server[201] = {};
  // Tailnet (DeviceProfile::tailnet), only when the page sent it: whether to reach
  // Hermes over the tailnet, and a new auth key (empty: keep the saved one).
  bool tailnet_given = false;
  bool tailnet_on = false;
  char ts_key[121] = {};
  // The whole new list in order, when the page sent one (0: `ssid` goes first).
  size_t listed = 0;
  struct { char ssid[33], password[65]; } list[5] = {};
};

// A Tailscale auth key as the admin console prints it: tskey-<kind>-<id>-<secret>.
bool valid_tailnet_key(std::string_view key);

// The setup form's largest JSON body: five new networks and every other field at its limit.
constexpr size_t kWifiSetupBody = 2048;
// `saved` has the passwords of the listed networks that came without one.
bool parse_wifi_setup(std::string_view body, std::string_view nonce, const WifiNetworks& saved, WifiCredentials& out,
                      std::string& error);

}  // namespace hg
