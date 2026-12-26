#include "hg/setup.hpp"

#include <cstring>

#include "hg/json.hpp"
#include "hg/wifi_networks.hpp"

namespace hg {
namespace {

bool server_url(std::string_view url) {
  size_t start = url.substr(0, 5) == "ws://" ? 5 : url.substr(0, 6) == "wss://" ? 6 : 0;
  if (!start || url.size() > 200) return false;
  for (unsigned char c : url) if (c <= 0x20 || c >= 0x7f || c == '#' || c == '\\') return false;
  std::string_view authority = url.substr(start, url.find_first_of("/?", start) - start);
  if (authority.empty() || authority.find('@') != std::string_view::npos) return false;
  size_t port = std::string_view::npos;
  if (authority.front() == '[') {
    size_t end = authority.find(']');
    if (end == std::string_view::npos || end <= 2) return false;
    for (char c : authority.substr(1, end - 1))
      if (std::string_view("0123456789abcdefABCDEF:.").find(c) == std::string_view::npos) return false;
    if (end + 1 < authority.size()) {
      if (authority[end + 1] != ':') return false;
      port = end + 2;
    }
  } else {
    size_t colon = authority.find(':');
    auto host = authority.substr(0, colon);
    if (host.empty()) return false;
    for (char c : host)
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    if (colon != std::string_view::npos) port = colon + 1;
  }
  if (port != std::string_view::npos) {
    auto digits = authority.substr(port);
    if (digits.empty() || digits.size() > 5) return false;
    unsigned value = 0;
    for (char c : digits) {
      if (c < '0' || c > '9') return false;
      value = value * 10 + static_cast<unsigned>(c - '0');
    }
    if (!value || value > 65535) return false;
  }
  return true;
}

}  // namespace

bool valid_tailnet_key(std::string_view key) {
  if (key.size() < 12 || key.size() > 120 || key.substr(0, 6) != "tskey-") return false;
  for (unsigned char c : key)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  return true;
}

// The list the page sent. An entry without a password keeps the saved one.
static std::string parse_list(const json::Value& list, const WifiNetworks& saved, WifiCredentials& out) {
  if (list.elements().empty()) return "Keep or add at least one network";
  if (list.elements().size() > WifiNetworks::kMax) return "The gadget keeps up to five networks";
  for (const auto& e : list.elements()) {
    const std::string ssid = e["ssid"].as_string();
    std::string password = e["password"].as_string();
    if (!e["password"].is_string()) {
      const size_t at = saved.find(ssid);
      if (at == saved.size()) return "The saved networks changed. Reload this page.";
      password = saved.all()[at].password;
    } else if (const std::string error = wifi_network_error(ssid, password); !error.empty()) {
      return ssid + ": " + error;
    }
    // `set wifi_ssid` and `set wifi_pass` take any length.
    if (ssid.size() >= sizeof(out.list[0].ssid) || password.size() >= sizeof(out.list[0].password))
      return ssid + ": forget this network and add it again";
    for (size_t i = 0; i < out.listed; ++i)
      if (ssid == out.list[i].ssid) return "Invalid setup request";
    auto& to = out.list[out.listed++];
    std::memcpy(to.ssid, ssid.data(), ssid.size());
    std::memcpy(to.password, password.data(), password.size());
  }
  return {};
}

bool parse_wifi_setup(std::string_view body, std::string_view nonce, const WifiNetworks& saved, WifiCredentials& out,
                      std::string& error) {
  json::Value form;
  if (body.size() > kWifiSetupBody || !json::parse(body, form, nullptr, 3) || !form.is_object()) {
    error = "Invalid setup request"; return false;
  }
  if (nonce.empty() || form["nonce"].as_string() != nonce) {
    error = "Setup session expired. Reload this page."; return false;
  }
  WifiCredentials valid;
  if (form["networks"].is_array()) {
    error = parse_list(form["networks"], saved, valid);
    if (!error.empty()) return false;
    // From here on as without a list, with the network to join first, if any.
    size_t at = 0;
    while (at < valid.listed && form["ssid"].as_string() != valid.list[at].ssid) ++at;
    if (at == valid.listed && !form["ssid"].as_string().empty()) { error = "Invalid setup request"; return false; }
    form.set("ssid", at < valid.listed ? valid.list[at].ssid : "").set("password", at < valid.listed ? valid.list[at].password : "");
  }
  if (!form["ssid"].is_string() || !form["password"].is_string() || !form["server"].is_string()) {
    error = "Enter the network name, password and gateway address"; return false;
  }
  const auto& ssid = form["ssid"].as_string();
  const auto& password = form["password"].as_string();
  const auto& server = form["server"].as_string();
  error = valid.listed ? std::string() : wifi_network_error(ssid, password);
  if (!error.empty()) return false;
  if (!server_url(server)) { error = "Enter a ws:// or wss:// gateway address with a host"; return false; }
  // Optional: the page sends these only on a board that can join a tailnet.
  const json::Value& tailnet = form["tailnet"];
  const json::Value& ts_key = form["ts_key"];
  if ((!tailnet.is_null() && !tailnet.is_bool()) || (!ts_key.is_null() && !ts_key.is_string())) {
    error = "Invalid setup request"; return false;
  }
  const std::string key = ts_key.is_string() ? ts_key.as_string() : std::string();
  if (!key.empty() && !valid_tailnet_key(key)) {
    error = "Enter a Tailscale auth key (tskey-...), or leave it empty"; return false;
  }
  std::memcpy(valid.ssid, ssid.data(), ssid.size());
  std::memcpy(valid.password, password.data(), password.size());
  std::memcpy(valid.server, server.data(), server.size());
  valid.tailnet_given = tailnet.is_bool();
  valid.tailnet_on = tailnet.is_bool() && tailnet.as_bool();
  std::memcpy(valid.ts_key, key.data(), key.size());
  out = valid;
  error.clear();
  return true;
}

}  // namespace hg
