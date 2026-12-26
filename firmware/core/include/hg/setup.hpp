#pragma once

#include <string>
#include <string_view>

namespace hg {

// Fixed-size payload copied through the port's event queue after validation.
struct WifiCredentials {
  char ssid[33] = {};
  char password[65] = {};
  char server[201] = {};
  // Tailnet (DeviceProfile::tailnet), only when the page sent it: whether to reach
  // Hermes over the tailnet, and a new auth key (empty: keep the saved one).
  bool tailnet_given = false;
  bool tailnet_on = false;
  char ts_key[121] = {};
  // A Cloudflare Access service token for `server`, both or neither (empty: none was entered).
  char cf_id[129] = {};
  char cf_secret[71] = {};
};

// A Cloudflare Access service token. The WebSocket upgrade carries it, so that a gateway
// behind Access lets the device through.
struct CfAccess {
  std::string id, secret;
  bool empty() const { return secret.empty(); }
};

// Why the pair is no service token, or empty when it is. Never contains the values.
std::string cf_access_error(std::string_view id, std::string_view secret);
// A pasted value without the spaces around it or its header name ("CF-Access-Client-Id: ...").
std::string clean_cf_value(std::string_view value);
// The token as it is stored: with the one server it belongs to, so that it can't be sent to
// another, whatever changes the `server` setting (an older firmware included).
std::string cf_access_record(std::string_view url, const CfAccess& access);
// The stored token when `url` is its server and is wss://, else an empty one.
CfAccess cf_access_for(std::string_view record, std::string_view url);

bool valid_server_url(std::string_view url);

// A Tailscale auth key as the admin console prints it: tskey-<kind>-<id>-<secret>.
bool valid_tailnet_key(std::string_view key);

// The setup form's largest JSON body: every field at its limit, with quotes escaped.
constexpr size_t kWifiSetupBody = 1536;
bool parse_wifi_setup(std::string_view body, std::string_view nonce, WifiCredentials& out, std::string& error);

}  // namespace hg
