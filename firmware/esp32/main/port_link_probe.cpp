// The Wi-Fi reachability check for the phone relay; see WifiProbe in port.hpp.
#include "port.hpp"

#include <cerrno>
#include <cstring>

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
  policy.wifi_probe(reached, now_ms);
}

void WifiProbe::tick(bool armed, uint32_t now_ms, const std::function<std::string()>& server_url, hg::LinkPolicy& policy) {
  if (!armed) {
    reset();
    armed_ = false;
    return;
  }
  auto* addr = reinterpret_cast<sockaddr_in*>(addr_);
  static_assert(sizeof(addr_) >= sizeof(sockaddr_in));
  if (!armed_) {
    armed_ = true;
    resolved_ = false;
    lookup_at_ = now_ms;
  }
  if (!resolved_) {
    if (static_cast<int32_t>(now_ms - lookup_at_) < 0) return;
    std::string host;
    uint16_t port = 0;
    if (hg::ws_host_port(server_url(), host, port)) {
      addrinfo hints{};
      hints.ai_family = AF_INET;
      hints.ai_socktype = SOCK_STREAM;
      addrinfo* res = nullptr;
      if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res) {
        std::memcpy(addr, res->ai_addr, sizeof(sockaddr_in));
        addr->sin_port = htons(port);
        resolved_ = true;
      }
      if (res) freeaddrinfo(res);
    }
    if (!resolved_) {
      ESP_LOGW(TAG, "can't resolve Hermes's host for the Wi-Fi check");
      lookup_at_ = now_ms + kLookupRetryMs;
      policy.wifi_probe(false, now_ms);
      return;
    }
    next_at_ = now_ms;
  }
  if (sock_ < 0) {
    if (static_cast<int32_t>(now_ms - next_at_) < 0) return;
    sock_ = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_ < 0) {
      next_at_ = now_ms + kEveryMs;
      return;
    }
    fcntl(sock_, F_SETFL, fcntl(sock_, F_GETFL, 0) | O_NONBLOCK);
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
