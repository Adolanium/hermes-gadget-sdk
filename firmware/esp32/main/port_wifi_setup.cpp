#include "port.hpp"

#include <cstring>
#include <cstdio>
#include <utility>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "sdkconfig.h"
#include "wifi_setup_page.hpp"

namespace hgp {
namespace {

std::string random_hex(size_t bytes) {
  uint8_t random[16];
  esp_fill_random(random, bytes);
  constexpr char hex[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < bytes; ++i) { out += hex[random[i] >> 4]; out += hex[random[i] & 15]; }
  return out;
}

esp_err_t error_response(httpd_req_t* req, const char* status, const std::string& message) {
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  auto result = hg::json::Value::object();
  result.set("error", message);
  return httpd_resp_sendstr(req, result.dump().c_str());
}

// The IPv4 address of a socket name. With IPv6 enabled, esp_http_server listens
// on a dual-stack IPv6 socket and lwIP reports IPv4 clients as ::ffff:a.b.c.d.
bool ipv4_of(const sockaddr_storage& addr, uint32_t& out) {
  if (addr.ss_family == AF_INET) {
    out = reinterpret_cast<const sockaddr_in&>(addr).sin_addr.s_addr;
    return true;
  }
#if CONFIG_LWIP_IPV6
  if (addr.ss_family == AF_INET6) {
    static constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    const auto& ip6 = reinterpret_cast<const sockaddr_in6&>(addr).sin6_addr;
    if (std::memcmp(ip6.s6_addr, kMapped, sizeof(kMapped)) != 0) return false;
    std::memcpy(&out, ip6.s6_addr + 12, sizeof(out));
    return true;
  }
#endif
  return false;
}

bool local_request(httpd_req_t* req) {
  sockaddr_storage local{}, peer{};
  uint32_t local_ip = 0, peer_ip = 0;
  socklen_t length = sizeof(local);
  esp_netif_ip_info_t info{};
  auto* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (!ap || esp_netif_get_ip_info(ap, &info) != ESP_OK ||
      getsockname(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr*>(&local), &length) != 0 ||
      !ipv4_of(local, local_ip) || local_ip != info.ip.addr) return false;
  esp_netif_ip_info_t station{};
  auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (sta && esp_netif_get_ip_info(sta, &station) == ESP_OK && station.ip.addr &&
      (station.ip.addr & station.netmask.addr) == (info.ip.addr & station.netmask.addr)) return false;
  length = sizeof(peer);
  if (getpeername(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr*>(&peer), &length) != 0 ||
      !ipv4_of(peer, peer_ip) || (peer_ip & info.netmask.addr) != (info.ip.addr & info.netmask.addr)) return false;
  char host[32], origin[64];
  if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
      (std::strcmp(host, "192.168.4.1") && std::strcmp(host, "192.168.4.1:80"))) return false;
  if (httpd_req_get_hdr_value_len(req, "Origin") &&
      (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
       (std::strcmp(origin, "http://192.168.4.1") && std::strcmp(origin, "http://192.168.4.1:80")))) return false;
  return true;
}

}  // namespace

void Wifi::setup_status(std::string status) {
  std::lock_guard<std::mutex> lock(setup_mutex_);
  setup_state_ = std::move(status);
}

// What a page loaded before now would save is out of date: it has to reload. After a save,
// the page that sent it goes on, and must see the state and the new nonce together.
void Wifi::outdate_setup_page(bool saved) {
  std::lock_guard<std::mutex> lock(setup_mutex_);
  nonce_ = random_hex(16);
  if (!saved) return;
  setup_state_ = "saved";
  accepting_setup_ = true;
}

std::string Wifi::start_setup() {
  if (!radio_) return {};
  if (closing_ap_) return {};
  if (!http_) {
    esp_netif_ip_info_t station{};
    auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &station) == ESP_OK && station.ip.addr &&
        (station.ip.addr & station.netmask.addr) == (inet_addr("192.168.4.1") & station.netmask.addr)) return {};
    uint8_t mac[6];
    // The ESP32-P4 has no radio and no SoftAP MAC of its own: esp_read_mac fails there
    // ("mac type is incorrect"). Ask the Wi-Fi coprocessor, then fall back to the base MAC.
    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) != ESP_OK && esp_wifi_get_mac(WIFI_IF_AP, mac) != ESP_OK &&
        esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK && esp_efuse_mac_get_default(mac) != ESP_OK) {
      ESP_LOGE("hg.wifi", "Wi-Fi setup: no MAC address to name the setup network");
      return {};
    }
    char name[24];
    std::snprintf(name, sizeof(name), "Hermes-%02X%02X", mac[4], mac[5]);
    {
      std::lock_guard<std::mutex> lock(setup_mutex_);
      ap_name_ = name;
      ap_password_ = random_hex(8);
      nonce_ = random_hex(16);
      setup_state_ = "ready";
      accepting_setup_ = true;
    }
    wifi_config_t wifi = {};
    std::memcpy(wifi.ap.ssid, ap_name_.data(), ap_name_.size());
    wifi.ap.ssid_len = static_cast<uint8_t>(ap_name_.size());
    std::memcpy(wifi.ap.password, ap_password_.data(), ap_password_.size());
    wifi.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi.ap.max_connection = 2;
    wifi.ap.channel = 1;
    wifi.ap.pmf_cfg.capable = true;
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &wifi) != ESP_OK) {
      ESP_LOGE("hg.wifi", "Wi-Fi setup: the access point could not be configured");
      stop_setup(); return {};
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_open_sockets = 3;
    config.recv_wait_timeout = 1;
    config.send_wait_timeout = 3;
    config.lru_purge_enable = true;
    if (httpd_start(&http_, &config) != ESP_OK) { stop_setup(); return {}; }
    for (const auto& route : {std::pair<const char*, httpd_method_t>{"/", HTTP_GET},
                             {"/api/setup", HTTP_GET}, {"/api/setup", HTTP_POST}}) {
      httpd_uri_t uri = {};
      uri.uri = route.first;
      uri.method = route.second;
      uri.handler = &Wifi::setup_http;
      uri.user_ctx = this;
      if (httpd_register_uri_handler(http_, &uri) != ESP_OK) { stop_setup(); return {}; }
    }
    setup_until_ = static_cast<uint32_t>(esp_timer_get_time() / 1000) + 600000;
    close_at_ = 0;
  }
  return "Network: " + ap_name_ + "\nPassword: " + ap_password_ +
         "\nOpen http://192.168.4.1\nAvailable for 10 minutes.";
}

// The temporary network's credentials. Returns empty fields when setup is not
// running, so the setup screen simply shows no code.
hg::WifiSetupAp Wifi::setup_ap() {
  std::lock_guard<std::mutex> lock(setup_mutex_);
  hg::WifiSetupAp ap;
  if (!accepting_setup_) return ap;
  ap.ssid = ap_name_;
  ap.password = ap_password_;
  return ap;
}

void Wifi::stop_setup() {
  if (!radio_) return;
  {
    std::lock_guard<std::mutex> lock(setup_mutex_);
    accepting_setup_ = false;
  }
  if (http_) { httpd_stop(http_); http_ = nullptr; }
  // The HTTP server is gone. Keep retrying in tick() if the radio is slow to switch.
  esp_err_t mode_err = ESP_FAIL;
  for (int attempt = 0; attempt < 3 && mode_err != ESP_OK; ++attempt) {
    if (attempt) vTaskDelay(pdMS_TO_TICKS(100));
    mode_err = esp_wifi_set_mode(WIFI_MODE_STA);
  }
  closing_ap_ = mode_err != ESP_OK;
  if (closing_ap_) {
    retry_close_at_ = static_cast<uint32_t>(esp_timer_get_time() / 1000) + 2000;
    ESP_LOGE("hg.wifi", "Wi-Fi setup: could not leave AP+STA mode (%s); the setup network may stay up",
             esp_err_to_name(mode_err));
  }
  {
    std::lock_guard<std::mutex> lock(setup_mutex_);
    nonce_.clear();
    ap_password_.clear();
    setup_state_.clear();
  }
  close_at_ = 0;
  const bool list_saved = std::exchange(list_saved_, false);
  if (joining_ || save_failed_) {
    save_failed_ = false;
    reconfigure();
  } else if (list_saved) {
    networks_changed(false);
  }
}

esp_err_t Wifi::setup_http(httpd_req_t* req) {
  auto* self = static_cast<Wifi*>(req->user_ctx);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
  httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(req, "Content-Security-Policy",
                     "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'");
  if (!local_request(req)) return error_response(req, "403 Forbidden", "Open setup from the device's temporary Wi-Fi network");
  if (req->method == HTTP_GET && std::strcmp(req->uri, "/") == 0) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, reinterpret_cast<const char*>(setup_page), sizeof(setup_page));
  }
  if (req->method == HTTP_GET) {
    auto result = hg::json::Value::object();
    {
      std::lock_guard<std::mutex> lock(self->setup_mutex_);
      result.set("nonce", self->nonce_).set("state", self->setup_state_).set("attempt", self->setup_attempt_)
          .set("networks", self->setup_list_);
    }
    result.set("ssid", hg::WifiNetworks::read_setting(*self->storage_, "wifi_ssid").value_or(CONFIG_HG_DEFAULT_WIFI_SSID));
    result.set("server", hg::WifiNetworks::read_setting(*self->storage_, "server").value_or(CONFIG_HG_DEFAULT_SERVER_URL));
    if (TailnetLink::supported()) {
      // Whether the board can reach Hermes over a tailnet, as the settings stand; never the key.
      auto tailnet = hg::json::Value::object();
      tailnet.set("on", hg::WifiNetworks::read_setting(*self->storage_, "tailnet").value_or("off") == "on")
          .set("key", !hg::WifiNetworks::read_setting(*self->storage_, "ts_key").value_or("").empty());
      result.set("tailnet", tailnet);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, result.dump().c_str());
  }
  char type[64];
  if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
      std::strncmp(type, "application/json", 16) != 0 || req->content_len == 0 || req->content_len > hg::kWifiSetupBody)
    return error_response(req, "400 Bad Request", "Send a JSON setup request up to 2048 bytes");
  std::string body(req->content_len, '\0');
  size_t received = 0;
  const int64_t started = esp_timer_get_time();
  while (received < body.size()) {
    if (esp_timer_get_time() - started >= 3000000)
      return error_response(req, "408 Request Timeout", "Request timed out. Try again.");
    int size = httpd_req_recv(req, &body[received], body.size() - received);
    if (size <= 0) return error_response(req, "408 Request Timeout", "Request timed out. Try again.");
    received += static_cast<size_t>(size);
  }
  unsigned attempt;
  hg::WifiCredentials credentials;
  const auto saved = hg::WifiNetworks::load(*self->storage_);
  std::string error;
  {
    std::lock_guard<std::mutex> lock(self->setup_mutex_);
    if (!self->accepting_setup_) return error_response(req, "409 Conflict", "Wait for the current connection attempt");
    if (!hg::parse_wifi_setup(body, self->nonce_, saved, credentials, error)) return error_response(req, "400 Bad Request", error);
    if (!events::post(EventType::WifiProvision, &credentials, sizeof(credentials)))
      return error_response(req, "503 Service Unavailable", "Device busy. Try again.");
    self->accepting_setup_ = false;
    self->setup_state_ = "joining";
    // A failed join or save lets a different phone submit before the first polls again.
    attempt = ++self->setup_attempt_;
  }
  auto result = hg::json::Value::object();
  result.set("state", "joining").set("attempt", attempt);
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, result.dump().c_str());
}

}  // namespace hgp
