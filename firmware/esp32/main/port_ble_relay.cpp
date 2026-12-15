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
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_l2cap.h"

namespace hgp {
namespace {
const char* TAG = "hg.relay";
constexpr uint16_t kSdu = 512;
constexpr UBaseType_t kTxItems = 64;
constexpr UBaseType_t kTxReserved = 4;    // closed and pong frames always fit
constexpr UBaseType_t kTxBulkReserve = 12;  // media is refused first
constexpr uint32_t kStallTimeoutMs = 5000;
constexpr int kBufferRetries = 500;  // ~5 s at one tick each
BleRelayTransport* g_self = nullptr;

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
}  // namespace

void ble_relay_on_sync() {
  if (g_self) g_self->on_sync();
}

bool BleRelayTransport::begin(PhoneLink& phone, hg::AudioEncoder* encoder, uint32_t mic_rate) {
  phone_ = &phone;
  tx_ = xQueueCreate(kTxItems, sizeof(Chunk));
  if (!tx_) return false;
  // The send task's stack in PSRAM where possible: internal RAM is the scarce part.
  if (xTaskCreateWithCaps(&BleRelayTransport::tx_task, "hg-relay-tx", 3072, this, 5, &tx_task_, MALLOC_CAP_SPIRAM) != pdPASS &&
      xTaskCreate(&BleRelayTransport::tx_task, "hg-relay-tx", 3072, this, 5, &tx_task_) != pdPASS) {
    ESP_LOGE(TAG, "out of memory for the relay");
    return false;
  }
  hg::RelayLink::Events ev;
  ev.opened = [this] { events::post(EventType::RelayOpen, nullptr, 0, gen_.load()); };
  ev.text = [this](std::string_view t) { events::post(EventType::RelayText, t.data(), t.size(), gen_.load()); };
  ev.binary = [this](const uint8_t* d, size_t n) { events::post(EventType::RelayBinary, d, n, gen_.load()); };
  ev.closed = [this](std::string_view why) {
    events::post(EventType::RelayClosed, why.data(), why.size(), gen_.load());
    wanted_ = false;
    phone_->set_relay_wanted(false);
  };
  link_ = new hg::RelayLink([this](const uint8_t* d, size_t n, bool bulk) { return enqueue(d, n, bulk); }, std::move(ev),
                            encoder, mic_rate);
  g_self = this;
  return true;
}

void BleRelayTransport::on_sync() {
  const int rc = ble_l2cap_create_server(kRelayPsm, kSdu, &BleRelayTransport::on_l2cap, this);
  if (rc == 0) ESP_LOGI(TAG, "relay channel server on PSM 0x%04x", kRelayPsm);
  else ESP_LOGE(TAG, "relay channel server didn't start (%d)", rc);
}

void BleRelayTransport::connect(const std::string& url, const std::string& subprotocol) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (link_->active()) link_->close("peer", "device reconnecting");
  ++gen_;
  url_ = url;
  subprotocol_ = subprotocol;
  if (chan_.load()) {
    link_->start(url_, subprotocol_, now_ms());
  } else {
    wanted_ = true;
    phone_->set_relay_wanted(true);  // the phone app opens the channel when it sees this
  }
}

bool BleRelayTransport::send_text(std::string_view text) {
  std::lock_guard<std::mutex> lock(mutex_);
  return link_->send_text(text);
}

bool BleRelayTransport::send_binary(const uint8_t* data, size_t len) {
  std::lock_guard<std::mutex> lock(mutex_);
  return link_->send_binary(data, len);  // packs 40 ms mic frames as Opus on this (the app) task
}

void BleRelayTransport::close() {
  std::lock_guard<std::mutex> lock(mutex_);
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

bool BleRelayTransport::enqueue(const uint8_t* data, size_t len, bool bulk) {
  ble_l2cap_chan* chan = chan_.load();
  if (!tx_ || !chan || !len) return false;
  if (uxQueueSpacesAvailable(tx_) <= kTxReserved + (bulk ? kTxBulkReserve : 0)) return false;
  auto* copy = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!copy) copy = static_cast<uint8_t*>(malloc(len));
  if (!copy) return false;
  std::memcpy(copy, data, len);
  const Chunk c{chan, copy, len};
  if (xQueueSend(tx_, &c, 0) != pdTRUE) {
    heap_caps_free(copy);
    return false;
  }
  return true;
}

void BleRelayTransport::tx_task(void* arg) {
  auto* self = static_cast<BleRelayTransport*>(arg);
  for (;;) {
    Chunk c;
    if (xQueueReceive(self->tx_, &c, pdMS_TO_TICKS(100)) == pdTRUE) {
      // Bytes for a channel that has since closed are dropped; a session reusing
      // the same channel still gets its predecessor's `closed` first, in order.
      for (size_t at = 0; at < c.len && c.chan == self->chan_.load();) {
        const size_t n = std::min<size_t>(self->peer_sdu_.load(), c.len - at);
        if (!self->send_sdu(c.chan, c.data + at, n)) {
          self->drop_channel(c.chan, "send failed");
          break;
        }
        at += n;
      }
      heap_caps_free(c.data);
    }
    std::lock_guard<std::mutex> lock(self->mutex_);
    self->link_->tick(now_ms());
  }
}

// One SDU onto the channel. ble_l2cap_send ownership, in this IDF: 0 sent;
// ESTALLED kept, wait for TX_UNSTALLED; EBUSY / EBADDATA still ours; anything else
// freed by NimBLE, perhaps half sent, so the stream can't go on (relay spike).
bool BleRelayTransport::send_sdu(ble_l2cap_chan* chan, const uint8_t* data, size_t len) {
  for (int tries = 0; tries < kBufferRetries; ++tries) {
    if (chan_.load() != chan) return false;
    os_mbuf* om = ble_hs_mbuf_from_flat(data, static_cast<uint16_t>(len));
    if (!om) {
      vTaskDelay(1);  // no buffer free yet: the data is still ours, wait a tick
      continue;
    }
    const int rc = ble_l2cap_send(chan, om);
    if (rc == 0) return true;
    if (rc == BLE_HS_ESTALLED) return ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kStallTimeoutMs)) > 0;
    if (rc == BLE_HS_EBUSY) {
      os_mbuf_free_chain(om);
      ulTaskNotifyTake(pdTRUE, 1);
      continue;
    }
    if (rc == BLE_HS_EBADDATA) os_mbuf_free_chain(om);
    ESP_LOGW(TAG, "channel send failed (%d)", rc);
    return false;
  }
  ESP_LOGW(TAG, "no Bluetooth buffers for 5 s");
  return false;
}

void BleRelayTransport::drop_channel(ble_l2cap_chan* chan, const char* why) {
  if (!chan_.compare_exchange_strong(chan, nullptr)) return;
  ESP_LOGW(TAG, "closing the relay channel: %s", why);
  ble_l2cap_disconnect(chan);  // its DISCONNECTED event ends the session
}

int BleRelayTransport::on_l2cap(ble_l2cap_event* event, void* arg) {
  auto* self = static_cast<BleRelayTransport*>(arg);
  switch (event->type) {
    case BLE_L2CAP_EVENT_COC_ACCEPT: {
      if (!phone_trusted(event->accept.conn_handle)) return BLE_HS_EAUTHEN;  // only a bonded phone
      if (self->chan_.load()) return BLE_HS_ENOMEM;                            // one channel at a time
      os_mbuf* rx = os_msys_get_pkthdr(kSdu, 0);
      if (!rx || ble_l2cap_recv_ready(event->accept.chan, rx) != 0) return BLE_HS_ENOMEM;
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_CONNECTED: {
      if (event->connect.status != 0) return 0;
      ble_l2cap_chan_info info;
      uint16_t sdu = kSdu;
      if (ble_l2cap_get_chan_info(event->connect.chan, &info) == 0) sdu = std::min<uint16_t>(kSdu, info.peer_coc_mtu);
      self->peer_sdu_ = sdu;
      self->chan_ = event->connect.chan;
      ESP_LOGI(TAG, "relay channel open (SDU %u)", sdu);
      std::lock_guard<std::mutex> lock(self->mutex_);
      if (self->wanted_.exchange(false)) {
        self->phone_->set_relay_wanted(false);
        self->link_->start(self->url_, self->subprotocol_, now_ms());
      }
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_DISCONNECTED: {
      self->chan_ = nullptr;
      ESP_LOGI(TAG, "relay channel closed");
      std::lock_guard<std::mutex> lock(self->mutex_);
      self->link_->channel_lost();
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_DATA_RECEIVED: {
      os_mbuf* om = event->receive.sdu_rx;
      uint8_t buf[kSdu];
      const uint16_t n = std::min<uint16_t>(OS_MBUF_PKTLEN(om), kSdu);
      os_mbuf_copydata(om, 0, n, buf);
      os_mbuf_free_chain(om);
      {
        std::lock_guard<std::mutex> lock(self->mutex_);
        self->link_->on_bytes(buf, n);
      }
      os_mbuf* rx = os_msys_get_pkthdr(kSdu, 0);
      if (!rx || ble_l2cap_recv_ready(event->receive.chan, rx) != 0) ESP_LOGE(TAG, "no buffer for the next SDU");
      return 0;
    }
    case BLE_L2CAP_EVENT_COC_TX_UNSTALLED:
      if (self->tx_task_) xTaskNotifyGive(self->tx_task_);
      return 0;
    default:
      return 0;
  }
}

}  // namespace hgp

#else  // no NimBLE or no L2CAP channels: the relay is never offered

namespace hgp {
void ble_relay_on_sync() {}
bool BleRelayTransport::begin(PhoneLink&, hg::AudioEncoder*, uint32_t) { return false; }
void BleRelayTransport::connect(const std::string&, const std::string&) {
  static const char kWhy[] = "relay unavailable";
  ++gen_;
  events::post(EventType::RelayClosed, kWhy, sizeof kWhy - 1, gen_.load());
}
bool BleRelayTransport::send_text(std::string_view) { return false; }
bool BleRelayTransport::send_binary(const uint8_t*, size_t) { return false; }
void BleRelayTransport::close() { ++gen_; }
bool BleRelayTransport::session_open() const { return false; }
std::string BleRelayTransport::last_error() const { return {}; }
void BleRelayTransport::on_sync() {}
}  // namespace hgp

#endif
