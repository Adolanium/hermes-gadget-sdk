// Hermes through the phone over a Bluetooth LE L2CAP channel. See
// BleRelayTransport in port.hpp and docs/protocol.md#relay-over-bluetooth.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM > 0
#include <algorithm>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "host/ble_hs.h"
#include "host/ble_l2cap.h"
#include "nimble/nimble_port.h"

namespace hgp {
namespace {
const char* TAG = "hg.relay";
constexpr UBaseType_t kTxItems = 64;
constexpr UBaseType_t kTxReserved = 4;      // closed and pong frames always fit
constexpr UBaseType_t kTxBulkReserve = 12;  // media is refused first
constexpr uint32_t kStallTimeoutMs = 5000;  // no credits back from the phone
constexpr uint32_t kStarvedTimeoutMs = 5000;  // no Bluetooth buffer, or the channel stays busy
constexpr uint32_t kKeepAwakeMs = 5000;        // GATT notify while a channel is open: L2CAP data doesn't wake an iPhone app
constexpr uint32_t kTickMs = 1000;            // RelayLink::tick, for the session's pings
constexpr uint32_t kRetryMs = 10;             // waiting for a Bluetooth buffer
BleRelayTransport* g_self = nullptr;
// Host task events; initialized on NimBLE's first sync (nimble_port_init sets up npl).
ble_npl_event g_pump;
ble_npl_callout g_retry;  // re-pumps a tick later while a buffer is short
ble_npl_callout g_tick;
bool g_npl_failed = false;  // host task

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
}  // namespace

void ble_relay_on_sync() {
  if (g_self) g_self->on_sync();
}

void ble_relay_on_reset() {
  if (g_self) g_self->on_reset();
}

void ble_relay_revoke() {
  if (g_self) g_self->revoke();
}

// RelayLink's events fire under mutex_, which the app task (the queue's reader)
// may be waiting for: posting there could stall both. They are copied into
// pending_ instead and posted, in order, once the lock is released. Each task
// posts what its own critical section made, so a session's events (all from the
// host task, or one failed start on the app task) keep their order.
class BleRelayTransport::Locked {
 public:
  explicit Locked(BleRelayTransport& t) : t_(t), lock_(t.mutex_) {}
  ~Locked() {
    std::vector<Event> made;
    made.swap(t_.pending_);
    lock_.unlock();
    bool missed_open = false;
    uint32_t generation = 0;
    for (Event& ev : made) {
      if (missed_open && ev.type != EventType::RelayClosed) {
        events::release(ev);  // payload from a session the app never saw open
        continue;
      }
      if (events::post_copied(ev)) continue;
      if (ev.type == EventType::RelayClosed) t_.lost_ = ev.generation;
      if (ev.type == EventType::RelayOpen) {
        missed_open = true;
        generation = ev.generation;
      }
    }
    if (missed_open) {
      Locked lock(t_);
      // The app may have reconnected while the queue was full. A close in the
      // same batch already ended the link, so close() then does nothing.
      if (generation == t_.gen_.load()) t_.link_->close("peer", "app missed relay open");
    }
  }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;

 private:
  BleRelayTransport& t_;
  std::unique_lock<std::mutex> lock_;
};

bool BleRelayTransport::begin(PhoneLink& phone, hg::AudioEncoder* encoder, uint32_t mic_rate) {
  phone_ = &phone;
  // In PSRAM where there is some: internal RAM is short on the Bluetooth boards.
  rx_ = static_cast<uint8_t*>(heap_caps_malloc(kSdu, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!rx_) rx_ = static_cast<uint8_t*>(malloc(kSdu));
  if (rx_) {
    tx_ = xQueueCreateWithCaps(kTxItems, sizeof(Chunk), MALLOC_CAP_SPIRAM);
    if (!tx_) tx_ = xQueueCreate(kTxItems, sizeof(Chunk));
  }
  if (!tx_) {
    heap_caps_free(rx_);
    rx_ = nullptr;
    ESP_LOGE(TAG, "out of memory for the relay");
    return false;
  }
  // Under mutex_ (see Locked). A payload that finds no memory is logged and counted
  // by copy(); a close still goes, without its reason.
  const auto defer = [this](EventType type, const void* data, size_t len) {
    Event e{type, gen_.load(), nullptr, len, nullptr};
    if (data && len && !(e.data = events::copy(data, len))) {
      if (type != EventType::RelayClosed) return;
      e.len = 0;
    }
    pending_.push_back(e);
  };
  hg::RelayLink::Events ev;
  ev.opened = [defer] { defer(EventType::RelayOpen, nullptr, 0); };
  ev.text = [defer](std::string_view t) { defer(EventType::RelayText, t.data(), t.size()); };
  ev.binary = [defer](const uint8_t* d, size_t n) { defer(EventType::RelayBinary, d, n); };
  ev.closed = [this, defer](std::string_view why) {
    defer(EventType::RelayClosed, why.data(), why.size());
    wanted_ = false;
    phone_->set_relay_wanted(false);
  };
  link_ = new hg::RelayLink([this](const uint8_t* d, size_t n, bool bulk) { return enqueue(d, n, bulk); }, std::move(ev),
                            encoder, mic_rate);
  g_self = this;  // last: NimBLE's sync reaches this object through it
  return true;
}

void BleRelayTransport::on_sync() {
  if (g_npl_failed) return;  // the relay stays unavailable: no channel server
  if (!npl_ready_) {
    ble_npl_event_init(&g_pump, &BleRelayTransport::on_pump, nullptr);
    const int retry = ble_npl_callout_init(&g_retry, nimble_port_get_dflt_eventq(), &BleRelayTransport::on_pump, nullptr);
    const int tick = ble_npl_callout_init(&g_tick, nimble_port_get_dflt_eventq(), &BleRelayTransport::on_tick, nullptr);
    if (retry != 0 || tick != 0) {
      ESP_LOGE(TAG, "relay timers didn't start (%d, %d); the relay is unavailable", retry, tick);
      g_npl_failed = true;
      return;
    }
    ble_npl_callout_reset(&g_tick, ble_npl_time_ms_to_ticks32(kTickMs));
    npl_ready_ = true;
  }
  const int rc = ble_l2cap_create_server(kRelayPsm, kSdu, &BleRelayTransport::on_l2cap, this);
  // A host reset can retain the server. Never count somebody else's PSM on first sync.
  registered_ = rc == 0 || (registered_ && rc == BLE_HS_EALREADY);
  server_ready_ = registered_;
  if (registered_) ESP_LOGI(TAG, "relay channel server on PSM 0x%04x", kRelayPsm);
  else ESP_LOGE(TAG, "relay channel server didn't start (%d)", rc);
}

void BleRelayTransport::on_reset() {
  server_ready_ = false;
  blocked_ = true;
  chan_ = nullptr;  // the reset invalidated it, so do not call disconnect
  ++epoch_;
  drop_chunks();
  Locked lock(*this);
  if (wanted_.exchange(false)) lost_ = gen_.load();  // still waiting for a channel
  phone_->set_relay_wanted(false);
  link_->channel_lost();
}

void BleRelayTransport::revoke() {
  // Do not hold the link mutex across NimBLE. Once this barrier returns, no
  // further queued SDU can enter the stack, including a stalled chunk's tail.
  blocked_ = true;
  std::lock_guard<std::mutex> barrier(send_mutex_);
  ++epoch_;
}

void BleRelayTransport::connect(const std::string& url, const std::string& subprotocol) {
  if (!link_) {  // begin() failed: the relay is never offered
    static const char kWhy[] = "relay unavailable";
    lost_ = ++gen_;
    events::post(EventType::RelayClosed, kWhy, sizeof kWhy - 1, gen_.load());
    return;
  }
  Locked lock(*this);
  if (link_->active()) link_->close("peer", "device reconnecting");
  ++gen_;
  if (!server_ready() || !phone_->ready()) {
    lost_ = gen_.load();
    return;
  }
  blocked_ = false;
  url_ = url;
  subprotocol_ = subprotocol;
  // A late opened/closed has no session id. Only CONNECTED on a fresh channel
  // may start a session. If the old channel is still here, DISCONNECTED asks
  // the phone for its replacement once the host task has retired it.
  wanted_ = true;
  if (!chan_.load()) phone_->set_relay_wanted(true);
}

bool BleRelayTransport::send_text(std::string_view text) {
  if (!link_) return false;
  Locked lock(*this);
  return link_->send_text(text);
}

bool BleRelayTransport::send_binary(const uint8_t* data, size_t len) {
  if (!link_) return false;
  Locked lock(*this);
  return link_->send_binary(data, len);  // waits for the Opus worker on mic frames
}

void BleRelayTransport::close() {
  if (!link_) {
    ++gen_;
    return;
  }
  Locked lock(*this);
  link_->close("peer", "device closed");
  wanted_ = false;
  phone_->set_relay_wanted(false);
  ++gen_;  // anything still in flight for this session is stale
}

bool BleRelayTransport::session_open() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return link_ && link_->open();
}

std::string BleRelayTransport::last_error() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return link_ ? link_->last_error() : std::string();
}

// Any task, under mutex_ (RelayLink's write). Copies the bytes for the host task,
// tagged with the channel they are for, and wakes it. No NimBLE calls: posting an
// npl event is a FreeRTOS queue send that can't fill (each event is queued once).
bool BleRelayTransport::enqueue(const uint8_t* data, size_t len, bool bulk) {
  const uint32_t epoch = epoch_.load();  // before chan_: a channel opening between them makes the tag stale
  if (blocked_ || !tx_ || !chan_.load() || !len) return false;
  if (uxQueueSpacesAvailable(tx_) <= kTxReserved + (bulk ? kTxBulkReserve : 0)) return false;
  auto* copy = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!copy) copy = static_cast<uint8_t*>(malloc(len));
  if (!copy) return false;
  std::memcpy(copy, data, len);
  const Chunk c{epoch, copy, len};
  if (xQueueSend(tx_, &c, 0) != pdTRUE) {
    heap_caps_free(copy);
    return false;
  }
  ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &g_pump);
  return true;
}

void BleRelayTransport::on_pump(ble_npl_event*) {
  if (g_self) g_self->pump();
}

// Host task: writes queued bytes to the channel as SDUs of up to peer_sdu_, and
// never blocks. ble_l2cap_send ownership, in this IDF: 0 sent; ESTALLED kept, it
// finishes when the phone returns credits (TX_UNSTALLED); EBUSY / EBADDATA still
// ours; anything else freed by NimBLE, perhaps half sent, so the stream can't go
// on (relay spike).
void BleRelayTransport::pump() {
  while (!stalled_) {
    if (!cur_.data) {
      if (xQueueReceive(tx_, &cur_, 0) != pdTRUE) return;
      at_ = 0;
    }
    ble_l2cap_chan* chan = chan_.load();
    if (blocked_ || !chan || cur_.epoch != epoch_.load() || at_ >= cur_.len) {
      // Done, or for a channel that has since closed.
      heap_caps_free(cur_.data);
      cur_ = {};
      continue;
    }
    const size_t n = std::min<size_t>(peer_sdu_.load(), cur_.len - at_);
    os_mbuf* om = ble_hs_mbuf_from_flat(cur_.data + at_, static_cast<uint16_t>(n));
    // No buffer free yet (om null) or EBUSY: the data is still ours, so the retry is safe.
    int rc = BLE_HS_EBUSY;
    if (om) {
      std::lock_guard<std::mutex> gate(send_mutex_);
      if (blocked_ || cur_.epoch != epoch_.load() || !phone_->ready()) {
        os_mbuf_free_chain(om);
        drop_chunks();
        return;
      }
      rc = ble_l2cap_send(chan, om);
    }
    if (rc == 0 || rc == BLE_HS_ESTALLED) {
      at_ += n;
      starved_ = false;
      if (rc == BLE_HS_ESTALLED) {
        stalled_ = true;
        stalled_since_ms_ = now_ms();
      }
      continue;
    }
    if (rc == BLE_HS_EBUSY) {  // try again a tick later
      if (om) os_mbuf_free_chain(om);
      const uint32_t now = now_ms();
      if (!starved_) {
        starved_ = true;
        starved_since_ms_ = now;
      } else if (now - starved_since_ms_ >= kStarvedTimeoutMs) {
        drop_channel(chan, "no Bluetooth buffers for 5 s");
        return;
      }
      ble_npl_callout_reset(&g_retry, ble_npl_time_ms_to_ticks32(kRetryMs));
      return;
    }
    if (rc == BLE_HS_EBADDATA) os_mbuf_free_chain(om);
    ESP_LOGW(TAG, "channel send failed (%d)", rc);
    drop_channel(chan, "send failed");
    return;
  }
}

// Host task.
void BleRelayTransport::drop_chunks() {
  heap_caps_free(cur_.data);
  cur_ = {};
  at_ = 0;
  stalled_ = false;
  starved_ = false;
  Chunk c;
  while (xQueueReceive(tx_, &c, 0) == pdTRUE) heap_caps_free(c.data);
}

// Host task: the byte stream can't go on. The channel's DISCONNECTED event ends
// the session, or this does when the disconnect can't be sent.
void BleRelayTransport::drop_channel(ble_l2cap_chan* chan, const char* why) {
  if (!chan_.compare_exchange_strong(chan, nullptr)) return;
  ++epoch_;
  drop_chunks();
  ESP_LOGW(TAG, "closing the relay channel: %s", why);
  const uint16_t conn = ble_l2cap_get_conn_handle(chan);
  const int rc = ble_l2cap_disconnect(chan);
  if (rc == 0) return;  // its DISCONNECTED event ends the session
  // No DISCONNECTED will come (likely out of buffers, as when the stream broke):
  // end the session now, and drop the phone's link, which frees the channel too.
  ESP_LOGW(TAG, "can't close the relay channel (%d); dropping the phone's link", rc);
  {
    Locked lock(*this);
    link_->channel_lost();
  }
  const int term = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
  if (term != 0) ESP_LOGE(TAG, "can't drop the phone's link (%d)", term);
}

void BleRelayTransport::on_tick(ble_npl_event*) {
  BleRelayTransport* self = g_self;
  if (!self) return;
  ble_npl_callout_reset(&g_tick, ble_npl_time_ms_to_ticks32(kTickMs));
  if (self->stalled_ && now_ms() - self->stalled_since_ms_ >= kStallTimeoutMs) {
    if (ble_l2cap_chan* chan = self->chan_.load()) self->drop_channel(chan, "no credits from the phone for 5 s");
  }
  if (self->chan_.load() && now_ms() - self->nudged_ms_ >= kKeepAwakeMs) {
    self->nudged_ms_ = now_ms();
    self->phone_->nudge_relay();
  }
  ble_l2cap_chan* finished = nullptr;
  {
    Locked lock(*self);
    self->link_->tick(now_ms());
    if (!self->link_->active()) finished = self->chan_.load();
  }
  // NimBLE may call back synchronously. Never hold the link mutex here.
  if (finished) self->drop_channel(finished, "session finished");
}

int BleRelayTransport::on_l2cap(ble_l2cap_event* event, void* arg) {
  auto* self = static_cast<BleRelayTransport*>(arg);
  switch (event->type) {
    case BLE_L2CAP_EVENT_COC_ACCEPT: {
      if (!self->server_ready() || self->blocked_ || !phone_trusted(event->accept.conn_handle)) return BLE_HS_EAUTHEN;
      if (!self->wanted_.load() || self->chan_.load()) return BLE_HS_ENOMEM;  // one channel at a time
      // recv_ready keeps the buffer even when it fails (ENOENT), so it is never freed here.
      os_mbuf* rx = os_msys_get_pkthdr(kSdu, 0);
      if (!rx || ble_l2cap_recv_ready(event->accept.chan, rx) != 0) return BLE_HS_ENOMEM;
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_CONNECTED: {
      if (event->connect.status != 0) return 0;
      if (self->blocked_ || !self->phone_->ready() || self->chan_.load() || !self->wanted_.load()) {
        ble_l2cap_disconnect(event->connect.chan);
        return 0;
      }
      ble_l2cap_chan_info info;
      uint16_t sdu = kSdu;
      if (ble_l2cap_get_chan_info(event->connect.chan, &info) == 0) sdu = std::min<uint16_t>(kSdu, info.peer_coc_mtu);
      self->drop_chunks();
      self->peer_sdu_ = sdu;
      ++self->epoch_;  // before chan_: see enqueue()
      self->chan_ = event->connect.chan;
      ESP_LOGI(TAG, "relay channel open (SDU %u)", sdu);
      Locked lock(*self);
      if (self->wanted_.exchange(false)) {
        self->phone_->set_relay_wanted(false);
        self->link_->start(self->url_, self->subprotocol_, now_ms());
      }
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_DISCONNECTED: {
      ble_l2cap_chan* cur = self->chan_.load();
      if (cur && cur != event->disconnect.chan) return 0;  // not the channel in use
      self->chan_ = nullptr;
      ++self->epoch_;
      self->drop_chunks();
      ESP_LOGI(TAG, "relay channel closed");
      Locked lock(*self);
      self->link_->channel_lost();
      if (self->wanted_.load()) self->phone_->set_relay_wanted(true);
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_DATA_RECEIVED: {
      ble_l2cap_chan* chan = event->receive.chan;
      os_mbuf* om = event->receive.sdu_rx;
      if (chan != self->chan_.load()) {  // a channel being dropped
        os_mbuf_free_chain(om);
        return 0;
      }
      const uint16_t n = std::min<uint16_t>(OS_MBUF_PKTLEN(om), kSdu);
      os_mbuf_copydata(om, 0, n, self->rx_);
      os_mbuf_free_chain(om);
      {
        Locked lock(*self);
        self->link_->on_bytes(self->rx_, n);
      }
      // One receive buffer per channel: without the next one it never receives again.
      // recv_ready keeps the buffer even when it fails (ENOENT), so it is never freed here.
      os_mbuf* rx = os_msys_get_pkthdr(kSdu, 0);
      if (!rx || ble_l2cap_recv_ready(chan, rx) != 0) self->drop_channel(chan, "no buffer for the next SDU");
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_TX_UNSTALLED:
      if (event->tx_unstalled.chan != self->chan_.load()) return 0;
      if (event->tx_unstalled.status != 0) {
        // The stalled SDU went out only in part: the stream is broken.
        self->drop_channel(event->tx_unstalled.chan, "send failed after a stall");
        return 0;
      }
      self->stalled_ = false;
      self->pump();
      return 0;
    default:
      return 0;
  }
}

}  // namespace hgp

#else  // no NimBLE or no L2CAP channels: the relay is never offered

namespace hgp {
void ble_relay_on_sync() {}
void ble_relay_on_reset() {}
void ble_relay_revoke() {}
bool BleRelayTransport::begin(PhoneLink&, hg::AudioEncoder*, uint32_t) { return false; }
void BleRelayTransport::connect(const std::string&, const std::string&) {
  static const char kWhy[] = "relay unavailable";
  lost_ = ++gen_;
  events::post(EventType::RelayClosed, kWhy, sizeof kWhy - 1, gen_.load());
}
bool BleRelayTransport::send_text(std::string_view) { return false; }
bool BleRelayTransport::send_binary(const uint8_t*, size_t) { return false; }
void BleRelayTransport::close() { ++gen_; }
bool BleRelayTransport::session_open() const { return false; }
std::string BleRelayTransport::last_error() const { return {}; }
void BleRelayTransport::on_sync() {}
void BleRelayTransport::on_reset() {}
void BleRelayTransport::revoke() {}
}  // namespace hgp

#endif
