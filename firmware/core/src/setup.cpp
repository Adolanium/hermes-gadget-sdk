#include "hg/setup.hpp"

#include <algorithm>
#include <cstring>

#include "hg/json.hpp"
#include "hg/wifi_networks.hpp"

namespace hg {
namespace {

bool only(std::string_view s, std::string_view allowed) { return s.find_first_not_of(allowed) == std::string_view::npos; }
constexpr std::string_view kHex = "0123456789abcdefABCDEF";
constexpr std::string_view kAlnum = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// 32 hex characters and ".access", which Cloudflare's API reference shows with a domain after it.
bool cf_id_ok(std::string_view id) {
  if (id.size() < 39 || id.size() > 128 || !only(id.substr(0, 32), kHex) || id.substr(32, 7) != ".access") return false;
  const std::string_view domain = id.substr(39);
  return domain.empty() || (domain.front() == '.' && domain.back() != '.' && domain.find("..") == std::string_view::npos &&
                            std::all_of(domain.begin(), domain.end(), [](char c) {
                              return kAlnum.find(c) != std::string_view::npos || c == '.' || c == '-';
                            }));
}

// "cfast_" and 48 characters (since August 2026), or the older 64 hex characters.
bool cf_secret_ok(std::string_view s) {
  return (s.size() == 54 && s.substr(0, 6) == "cfast_" && only(s.substr(6), kAlnum)) || (s.size() == 64 && only(s, kHex));
}

// "wss://host:port" in lower case.
std::string origin(std::string_view url) {
  const size_t scheme = url.find("://");
  if (scheme == std::string_view::npos) return {};
  std::string out(url.substr(0, url.find_first_of("/?", scheme + 3)));
  std::transform(out.begin(), out.end(), out.begin(), lower);
  return out;
}

}  // namespace

bool valid_server_url(std::string_view url) {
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

std::string cf_access_error(std::string_view id, std::string_view secret) {
  if (cf_id_ok(secret) || cf_secret_ok(id))
    return "These look swapped: the Client ID ends in .access, the Client Secret starts with cfast_ or is 64 hex characters";
  if (!cf_id_ok(id))
    return "Not a Cloudflare Client ID: expected 32 hex characters followed by .access, got " + std::to_string(id.size()) +
           " characters";
  if (!cf_secret_ok(secret))
    return "Not a Cloudflare Client Secret: expected cfast_ and 48 letters or digits, or 64 hex characters, got " +
           std::to_string(secret.size()) + " characters";
  return {};
}

std::string clean_cf_value(std::string_view value) {
  auto trim = [&value] {
    const size_t from = value.find_first_not_of(" \t\r\n");
    value = from == std::string_view::npos ? std::string_view() : value.substr(from, value.find_last_not_of(" \t\r\n") - from + 1);
  };
  trim();
  for (std::string_view name : {std::string_view("cf-access-client-id:"), std::string_view("cf-access-client-secret:")}) {
    if (value.size() < name.size() ||
        !std::equal(name.begin(), name.end(), value.begin(), [](char a, char b) { return a == lower(b); })) continue;
    value.remove_prefix(name.size());
    trim();
    break;
  }
  return std::string(value);
}

std::string cf_access_record(std::string_view url, const CfAccess& access) {
  json::Value v = json::Value::object();
  v.set("server", origin(url)).set("id", access.id).set("secret", access.secret);
  return v.dump();
}

CfAccess cf_access_for(std::string_view record, std::string_view url) {
  json::Value v;
  if (record.empty() || !json::parse(record, v) || !v.is_object()) return {};
  const std::string server = origin(url);
  if (server.substr(0, 6) != "wss://" || v["server"].as_string() != server) return {};
  CfAccess access{v["id"].as_string(), v["secret"].as_string()};
  return cf_access_error(access.id, access.secret).empty() ? access : CfAccess{};
}

bool valid_tailnet_key(std::string_view key) {
  if (key.size() < 12 || key.size() > 120 || key.substr(0, 6) != "tskey-") return false;
  for (unsigned char c : key)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  return true;
}

bool parse_wifi_setup(std::string_view body, std::string_view nonce, WifiCredentials& out, std::string& error) {
  json::Value form;
  if (body.size() > kWifiSetupBody || !json::parse(body, form, nullptr, 2) || !form.is_object()) {
    error = "Invalid setup request"; return false;
  }
  if (nonce.empty() || form["nonce"].as_string() != nonce) {
    error = "Setup session expired. Reload this page."; return false;
  }
  if (!form["ssid"].is_string() || !form["password"].is_string() || !form["server"].is_string()) {
    error = "Enter the network name, password and gateway address"; return false;
  }
  const auto& ssid = form["ssid"].as_string();
  const auto& password = form["password"].as_string();
  const auto& server = form["server"].as_string();
  error = wifi_network_error(ssid, password);
  if (!error.empty()) return false;
  if (!valid_server_url(server)) { error = "Enter a ws:// or wss:// gateway address with a host"; return false; }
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
  const json::Value& cf_id = form["cf_id"];
  const json::Value& cf_secret = form["cf_secret"];
  if ((!cf_id.is_null() && !cf_id.is_string()) || (!cf_secret.is_null() && !cf_secret.is_string())) {
    error = "Invalid setup request"; return false;
  }
  const CfAccess access{clean_cf_value(cf_id.str_or("")), clean_cf_value(cf_secret.str_or(""))};
  if (!access.id.empty() || !access.secret.empty()) {
    error = server.substr(0, 6) != "wss://" ? "Cloudflare Access needs a wss:// address" : cf_access_error(access.id, access.secret);
    if (!error.empty()) return false;
  }
  WifiCredentials valid;
  std::memcpy(valid.cf_id, access.id.data(), access.id.size());
  std::memcpy(valid.cf_secret, access.secret.data(), access.secret.size());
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
