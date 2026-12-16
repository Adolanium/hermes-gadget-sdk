// The Wi-Fi reachability check for the phone relay; see WifiProbe in port.hpp.
#include "port.hpp"

#include <cerrno>
#include <cstring>
#include <utility>

#include "esp_log.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

namespace hgp {
namespace {
const char* TAG = "hg.probe";
}

void WifiProbe::reset() {
  if (sock_ >= 0) {
    ::close(sock_);
    sock_ = -1;
  }
}

void WifiProbe::finish(bool reached, uint32_t now_ms, hg::LinkPolicy& policy) {
  reset();
  next_at_ = now_ms + kEveryMs;
  if (!reached) resolved_ = false;  // the host may have moved: look it up again next time
  policy.wifi_probe(reached, now_ms);
}

void WifiProbe::tick(bool armed, uint32_t now_ms, const std::function<std::string()>& server_url, hg::LinkPolicy& policy) {
  if (!armed) {  // the address and the lookup's backoff stay for the next time
    reset();
    if (armed_) policy.wifi_probe(false, now_ms);  // require fresh evidence after a pause
    armed_ = false;
    return;
  }
  auto* addr = reinterpret_cast<sockaddr_in*>(addr_);
  static_assert(sizeof(addr_) >= sizeof(sockaddr_in));
  if (!armed_) {
    armed_ = true;
    next_at_ = now_ms;
  }
  if (sock_ < 0) {
    if (static_cast<int32_t>(now_ms - next_at_) < 0) return;
    // Time for a check. The server may have changed since its address was found.
    std::string url = server_url();
    if (url != url_) {
      url_ = std::move(url);
      resolved_ = false;
      lookup_failed_ = false;
    }
    if (!resolved_) {
      if (lookup_failed_ && now_ms - lookup_failed_at_ < kLookupRetryMs) {
        next_at_ = lookup_failed_at_ + kLookupRetryMs;
        return;
      }
      std::string host;
      uint16_t port = 0;
      if (hg::ws_host_port(url_, host, port)) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res) {  // blocks
          std::memcpy(addr, res->ai_addr, sizeof(sockaddr_in));
          addr->sin_port = htons(port);
          resolved_ = true;
        }
        if (res) freeaddrinfo(res);
      }
      if (!resolved_) {
        ESP_LOGW(TAG, "can't resolve Hermes's host for the Wi-Fi check");
        lookup_failed_ = true;
        lookup_failed_at_ = now_ms;
        next_at_ = now_ms + kLookupRetryMs;
        policy.wifi_probe(false, now_ms);
        return;
      }
      lookup_failed_ = false;
    }
    sock_ = socket(AF_INET, SOCK_STREAM, 0);
    // Resource pressure is not evidence of recovery. Never let a failed
    // nonblocking setup turn the probe into a blocking connect on the UI task.
    if (sock_ < 0) return finish(false, now_ms, policy);
    const int flags = fcntl(sock_, F_GETFL, 0);
    if (flags < 0 || fcntl(sock_, F_SETFL, flags | O_NONBLOCK) < 0) return finish(false, now_ms, policy);
    const int rc = ::connect(sock_, reinterpret_cast<sockaddr*>(addr), sizeof(sockaddr_in));
    if (rc == 0) return finish(true, now_ms, policy);
    if (errno != EINPROGRESS) return finish(false, now_ms, policy);
    started_ = now_ms;
    return;
  }
  fd_set w;
  FD_ZERO(&w);
  FD_SET(sock_, &w);
  timeval tv{0, 0};
  if (select(sock_ + 1, nullptr, &w, nullptr, &tv) > 0) {
    int err = 0;
    socklen_t n = sizeof err;
    const bool ok = getsockopt(sock_, SOL_SOCKET, SO_ERROR, &err, &n) == 0;
    finish(ok && err == 0, now_ms, policy);
  } else if (now_ms - started_ >= kTimeoutMs) {
    finish(false, now_ms, policy);
  }
}

}  // namespace hgp
