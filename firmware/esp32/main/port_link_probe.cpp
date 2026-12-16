// The Wi-Fi reachability check for the phone relay; see WifiProbe in port.hpp.
#include "port.hpp"

#include <cerrno>
#include <utility>

#include "esp_log.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

namespace hgp {
namespace {
const char* TAG = "hg.probe";

// The app has one probe. A single slot bounds outstanding work even if DNS
// stalls across several turns. The worker never touches App, policy or sockets.
struct Lookup {
  enum State { Idle, Running, Done };
  std::atomic<State> state{Idle};
  std::string host;
  in_addr address{};
  bool found = false;
} lookup;

void resolve_host(void*) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  lookup.found = getaddrinfo(lookup.host.c_str(), nullptr, &hints, &res) == 0 && res && res->ai_addr &&
                 res->ai_addrlen >= sizeof(sockaddr_in);
  if (lookup.found) lookup.address = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr;
  if (res) freeaddrinfo(res);
  lookup.state = Lookup::Done;  // publish only after the last access to the slot
  vTaskDelete(nullptr);
}
}  // namespace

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

void WifiProbe::disarm(uint32_t now_ms, hg::LinkPolicy& policy) {
  if (!armed_) return;
  reset();
  policy.wifi_probe(false, now_ms);
  armed_ = false;
  resolved_ = false;
  // Let the worker finish without reusing its slot or accepting an answer
  // from the previous network, even when the hostname hasn't changed.
  discard_lookup_ = lookup.state != Lookup::Idle;
}

void WifiProbe::tick(bool armed, uint32_t now_ms, const std::function<std::string()>& server_url, hg::LinkPolicy& policy) {
  if (!armed) return disarm(now_ms, policy);
  if (!armed_) {
    armed_ = true;
    next_at_ = now_ms;
  }
  if (sock_ < 0) {
    if (static_cast<int32_t>(now_ms - next_at_) < 0) return;
    if (!resolved_ && lookup.state == Lookup::Running) return;
    // Time for a check. The server may have changed since its address was found.
    std::string url = server_url();
    if (url != url_) {
      policy.wifi_probe(false, now_ms);  // evidence belongs to the old endpoint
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
        port_ = port;
        if (lookup.state == Lookup::Done) {
          lookup.state = Lookup::Idle;
          if (discard_lookup_) {
            discard_lookup_ = false;
            return;
          }
          if (lookup.host == host) {
            resolved_ = lookup.found;
            if (resolved_) ipv4_ = lookup.address.s_addr;
          } else {
            // The configured host changed during resolution. Start fresh next tick.
            return;
          }
        } else if (inet_pton(AF_INET, host.c_str(), &ipv4_) == 1) {
          resolved_ = true;
        } else {
          lookup.host = std::move(host);
          lookup.state = Lookup::Running;
          if (xTaskCreate(resolve_host, "hg-probe-dns", 4096, nullptr, 2, nullptr) == pdPASS) return;
          lookup.state = Lookup::Idle;  // allocation failed: use normal retry backoff
        }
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
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ipv4_;
    addr.sin_port = htons(port_);
    const int rc = ::connect(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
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
