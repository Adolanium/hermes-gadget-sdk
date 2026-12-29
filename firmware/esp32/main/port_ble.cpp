// Phone companion link over Bluetooth LE (NimBLE). See PhoneLink in port.hpp and
// docs/protocol.md#phone-app-over-bluetooth.
//
// Threads: NimBLE's host task runs every GAP and GATT callback, and every call
// here that changes advertising or the bond store is moved onto it with an
// event. A worker task hands command lines to the app task as console requests
// (like the serial console) and notifies the replies.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include <algorithm>
#include <atomic>
#include <cstring>
#include <initializer_list>
#include <mutex>

#include "hg/phone_access.hpp"
#include "esp_random.h"
#include "nvs.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

extern "C" void ble_store_config_init(void);
#endif

namespace hgp {
namespace {
const char* TAG = "hg.phone";
}  // namespace

#if !CONFIG_BT_NIMBLE_ENABLED

bool PhoneLink::begin(const std::string&) {
  ESP_LOGE(TAG, "this board enables Bluetooth, but the build has no NimBLE: add the Bluetooth lines to its "
                "sdkconfig.defaults (docs/hardware-validation.md#bluetooth)");
  return false;
}
bool PhoneLink::open_pairing() { return false; }
void PhoneLink::close_pairing() {}
bool PhoneLink::forget() { return false; }
bool PhoneLink::allows_command(uint32_t) { return false; }
bool PhoneLink::current_generation(uint32_t) { return false; }
bool PhoneLink::current_pairing(uint32_t) { return false; }
bool PhoneLink::take_pairing_interruption() { return false; }
void PhoneLink::set_name(const std::string&) {}
bool PhoneLink::ready() const { return false; }
void PhoneLink::set_relay_wanted(bool) {}
void PhoneLink::nudge_relay() {}
bool phone_trusted(uint16_t) { return false; }

#else

namespace {

constexpr size_t kMaxLine = 256;        // the serial console's line limit too
constexpr uint32_t kReplyWaitMs = 3000;  // as long as the serial console waits
constexpr uint32_t kForgetDropMs = 1000;  // lets the reply to `phone forget` leave first
constexpr uint16_t kNone = BLE_HS_CONN_HANDLE_NONE;

// dc530001-7a2a-400f-b8f6-e87185576192 and its characteristics ...0002 (command)
// and ...0003 (reply), little-endian as NimBLE stores them.
constexpr uint8_t kUuidBase[16] = {0x92, 0x61, 0x57, 0x85, 0x71, 0xe8, 0xf6, 0xb8,
                                   0x0f, 0x40, 0x2a, 0x7a, 0x00, 0x00, 0x53, 0xdc};
ble_uuid128_t g_service_uuid, g_command_uuid, g_reply_uuid, g_relay_uuid;
ble_gatt_chr_def g_chrs[4];
ble_gatt_svc_def g_svcs[2];
uint16_t g_reply_handle = 0;
uint16_t g_relay_handle;
std::atomic<bool> g_relay_wanted{false};
std::atomic<bool> g_trusted{false};  // the connected phone passed ENC_CHANGE as bonded and authenticated
ble_npl_event g_relay_ev;

struct Line {
  uint32_t generation;
  uint16_t conn;
  uint16_t len;
  char text[kMaxLine + 1];
};
QueueHandle_t g_lines = nullptr;

std::atomic<bool> g_started{false};  // begin() succeeded; read from the app and host tasks
hg::PhoneAccess g_access;
SemaphoreHandle_t g_erased = nullptr;
hg::BondErase g_erase;
ble_store_delete_fn* g_store_delete = nullptr;
std::atomic<bool> g_synced{false};
uint32_t g_pairing_window = 0;  // host task, captured alongside g_pairing_conn
std::atomic<uint16_t> g_conn{kNone};
uint16_t g_pairing_conn = kNone;  // host task only: the connection shown a passkey
uint8_t g_own_addr_type = 0;
std::mutex g_name_mutex;
std::string g_name;

ble_npl_event g_update_ev, g_forget_ev;
ble_npl_callout g_drop;

void make_uuid(ble_uuid128_t& uuid, uint8_t n) {
  uuid.u.type = BLE_UUID_TYPE_128;
  std::memcpy(uuid.value, kUuidBase, sizeof(kUuidBase));
  uuid.value[12] = n;
}

int bonds() {
  int count = 0;
  ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &count);
  return count;
}

void post(PhoneSample::Kind kind, uint32_t passkey = 0) {
  PhoneSample s{kind, passkey, g_pairing_window, 0, false};
  if (kind == PhoneSample::Kind::Status) {
    s.paired = static_cast<uint8_t>(bonds());
    s.connected = g_conn.load() != kNone;
  }
  events::post(EventType::Phone, &s, sizeof(s), g_access.generation());
}

// A connection the console may be used from: encrypted with a paired phone's
// passkey-authenticated keys.
bool trusted(uint16_t conn) {
  if (g_access.revoked() || conn == g_pairing_conn || conn != g_conn.load()) return false;
  ble_gap_conn_desc d;
  return ble_gap_conn_find(conn, &d) == 0 && d.sec_state.encrypted && d.sec_state.authenticated &&
         d.sec_state.bonded;
}

int on_gap(ble_gap_event* event, void*);

// Host task. Advertises fast while pairing is open, slowly (about once a second)
// for a paired phone to reconnect, and not at all otherwise. One phone at a time.
void advertise() {
  if (!g_synced || g_access.revoked() || g_conn.load() != kNone) return;
  ble_gap_adv_stop();
  const bool pairing = g_access.window() != 0;
  if (!pairing && bonds() == 0) return;

  std::string name;
  {
    std::lock_guard<std::mutex> lock(g_name_mutex);
    name = g_name;
  }
  ble_svc_gap_device_name_set(name.c_str());
  ble_hs_adv_fields fields = {};
  fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
  fields.uuids128 = &g_service_uuid;
  fields.num_uuids128 = 1;
  fields.uuids128_is_complete = 1;
  ble_hs_adv_fields scan = {};
  if (name.size() > 29) name.resize(29);  // what fits in a scan response
  scan.name = reinterpret_cast<const uint8_t*>(name.data());
  scan.name_len = static_cast<uint8_t>(name.size());
  scan.name_is_complete = 1;
  int rc = ble_gap_adv_set_fields(&fields);
  if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&scan);
  ble_gap_adv_params params = {};
  params.conn_mode = BLE_GAP_CONN_MODE_UND;
  params.disc_mode = BLE_GAP_DISC_MODE_GEN;
  params.itvl_min = pairing ? BLE_GAP_ADV_FAST_INTERVAL1_MIN : BLE_GAP_ADV_ITVL_MS(1000);
  params.itvl_max = pairing ? BLE_GAP_ADV_FAST_INTERVAL1_MAX : BLE_GAP_ADV_ITVL_MS(1100);
  if (rc == 0) rc = ble_gap_adv_start(g_own_addr_type, nullptr, BLE_HS_FOREVER, &params, on_gap, nullptr);
  if (rc != 0) ESP_LOGE(TAG, "can't advertise (%d)", rc);
}

void on_update(ble_npl_event*) { advertise(); }

void on_relay(ble_npl_event*) {
  if (g_relay_handle) ble_gatts_chr_updated(g_relay_handle);  // notifies a subscribed phone
}

int on_relay_access(uint16_t, uint16_t, ble_gatt_access_ctxt* ctxt, void*) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;
  const uint8_t value[3] = {static_cast<uint8_t>(kRelayPsm & 0xff), static_cast<uint8_t>(kRelayPsm >> 8),
                            static_cast<uint8_t>(g_relay_wanted.load() ? 1 : 0)};
  return os_mbuf_append(ctxt->om, value, sizeof value) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

void on_drop(ble_npl_event*) {
  const uint16_t conn = g_conn.load();
  if (g_access.revoked() && conn != kNone) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

// NimBLE persists keys before ENC_CHANGE. Record the outstanding decision
// before releasing a passkey so a reset or failed rollback cannot turn an
// unapproved bond into a trusted reconnect. Only the host writes this flag.
nvs_handle_t g_pair_store;
bool g_pair_store_open = false;  // available even if Bluetooth startup later fails

void block_phones() {
  g_erase.begin();
  g_access.revoke();
  ESP_LOGW(TAG, "unconfirmed phone state; clear bonds with phone forget over USB");
}

bool load_pairing() {
  if (nvs_open("hg_phone", NVS_READWRITE, &g_pair_store) != ESP_OK) return false;
  g_pair_store_open = true;
  for (const char* key : {"pending", "forget"}) {
    uint8_t pending = 0;
    const auto rc = nvs_get_u8(g_pair_store, key, &pending);
    if (rc != ESP_OK && rc != ESP_ERR_NVS_NOT_FOUND) return false;
    if (pending) block_phones();
  }
  return true;
}

bool mark_pending(const char* key, bool pending) {
  if (nvs_set_u8(g_pair_store, key, pending ? 1 : 0) == ESP_OK &&
      nvs_commit(g_pair_store) == ESP_OK) return true;
  g_erase.fail();
  block_phones();
  return false;
}

bool mark_pairing(bool pending) {
  if (!g_erase.failed()) return mark_pending("pending", pending);
  block_phones();
  return false;
}

// Cover automatic eviction as well as the explicit peer deletions below.
// ENOENT is how NimBLE signals the end of a successful delete-all loop.
int checked_delete(int type, const union ble_store_key* key) {
  const int rc = g_store_delete(type, key);
  if (rc != 0 && rc != BLE_HS_ENOENT &&
      (type == BLE_STORE_OBJ_TYPE_PEER_SEC || type == BLE_STORE_OBJ_TYPE_OUR_SEC))
    g_erase.fail();
  return rc;
}

bool delete_peer(const ble_addr_t* addr) {
  const int rc = ble_store_util_delete_peer(addr);
  if (rc == 0) return true;
  g_erase.fail();
  ESP_LOGE(TAG, "bond deletion failed (%d); restart and retry over USB", rc);
  return false;
}

void on_forget(ble_npl_event*) {
  ble_gap_adv_stop();
  int peers = -1, local = -1;
  // A pairing still in flight can write new keys after the erase. Never
  // acknowledge it as complete. The owner can retry after disconnecting.
  if (g_pairing_conn == kNone && !g_erase.failed()) {
    if (ble_store_clear() == 0 &&
        ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &peers) == 0 && peers == 0 &&
        ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &local) == 0 && local == 0 &&
        mark_pairing(false) && mark_pending("forget", false))
      g_erase.confirm();
    else
      g_erase.fail();
  }
  if (g_conn.load() != kNone && ble_npl_callout_reset(&g_drop, ble_npl_time_ms_to_ticks32(kForgetDropMs)) != 0)
    on_drop(nullptr);
  xSemaphoreGive(g_erased);
}

void schedule(ble_npl_event* event) { ble_npl_eventq_put(nimble_port_get_dflt_eventq(), event); }

int on_gap(ble_gap_event* event, void*) {
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      if (event->connect.status != 0) {
        advertise();
        return 0;
      }
      if (g_access.revoked()) {
        ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
      }
      g_access.connection_changed();
      g_trusted = false;
      g_conn = event->connect.conn_handle;
#if CONFIG_BT_NIMBLE_50_FEATURE_SUPPORT
      // The relay asks for the 2M PHY. NimBLE itself asks for the maximum data
      // length after this callback; a second Set Data Length here timed out
      // with HCI 0x13 and wedged the controller on the 1.46.
      ble_gap_set_prefered_le_phy(event->connect.conn_handle, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK,
                                  BLE_GAP_LE_PHY_CODED_ANY);
#endif
      ESP_LOGI(TAG, "phone connected");
      post(PhoneSample::Kind::Status);
      return 0;

    case BLE_GAP_EVENT_DISCONNECT:
      ble_npl_callout_stop(&g_drop);
      g_access.connection_changed();
      g_conn = kNone;
      g_trusted = false;
      if (g_pairing_conn == event->disconnect.conn.conn_handle) {
        g_pairing_conn = kNone;
        block_phones();
        post(PhoneSample::Kind::Failed);
      }
      ESP_LOGI(TAG, "phone disconnected (%d)", event->disconnect.reason);
      post(PhoneSample::Kind::Status);
      advertise();
      return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
      advertise();
      return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION: {
      const uint16_t conn = event->passkey.conn_handle;
      const auto window = g_access.window();
      if (event->passkey.params.action != BLE_SM_IOACT_DISP || !window) {
        ESP_LOGW(TAG, "pairing refused: %s", window ? "the phone asked for another method" : "pairing is closed");
        ble_gap_terminate(conn, BLE_ERR_AUTH_FAIL);
        return 0;
      }
      if (g_access.revoked() || conn != g_conn.load() || g_pairing_conn != kNone || !mark_pairing(true)) {
        ble_gap_terminate(conn, BLE_ERR_AUTH_FAIL);
        return 0;
      }
      ble_sm_io io = {};
      io.action = BLE_SM_IOACT_DISP;
      io.passkey = esp_random() % 1000000;
      g_pairing_window = window;
      g_pairing_conn = conn;
      ble_sm_inject_io(conn, &io);
      post(PhoneSample::Kind::Passkey, io.passkey);
      return 0;
    }

    case BLE_GAP_EVENT_ENC_CHANGE: {
      const uint16_t conn = event->enc_change.conn_handle;
      const bool pairing_conn = conn == g_pairing_conn;
      if (pairing_conn) g_pairing_conn = kNone;
      ble_gap_conn_desc d;
      if (ble_gap_conn_find(conn, &d) != 0) {
        if (pairing_conn) {
          block_phones();
          post(PhoneSample::Kind::Failed);
        }
        return 0;
      }
      // Pairing that finishes after the window closed (CANCEL while the phone
      // still asked for the code) isn't kept either.
      const bool closed_too_soon = pairing_conn && !g_access.accepts_result(g_pairing_window);
      if (!g_access.revoked() && event->enc_change.status == 0 && d.sec_state.authenticated &&
          d.sec_state.bonded && !closed_too_soon && (!pairing_conn || mark_pairing(false))) {
        g_trusted = true;
        // A bonded phone caches this table; a phone bonded before the relay
        // characteristic existed never sees it without Service Changed (relay spike).
        ble_svc_gatt_changed(0x0001, 0xffff);
        if (pairing_conn) {
          ESP_LOGI(TAG, "phone paired");
          post(PhoneSample::Kind::Paired);
        }
        post(PhoneSample::Kind::Status);
        return 0;
      }
      // Without a passkey (Just Works) the keys prove nothing about who paired:
      // don't keep them.
      ESP_LOGW(TAG, "%s (%d); disconnecting",
               closed_too_soon ? "pairing finished after it closed" : "encryption without a paired phone's keys",
               event->enc_change.status);
      // A failed security procedure did not persist keys. A successful
      // but rejected one must roll back before we clear the pending flag.
      if (event->enc_change.status == 0 && !delete_peer(&d.peer_id_addr))
        block_phones();
      else if (pairing_conn)
        mark_pairing(false);
      if (pairing_conn) post(PhoneSample::Kind::Failed);
      ble_gap_terminate(conn, BLE_ERR_AUTH_FAIL);
      return 0;
    }

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
      // A phone that forgot this device pairs again, but only while pairing is open.
      if (!g_access.window()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
      ble_gap_conn_desc d;
      if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &d) != 0 || !delete_peer(&d.peer_id_addr))
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
      return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
  }
  return 0;
}

int on_access(uint16_t conn, uint16_t, ble_gatt_access_ctxt* ctxt, void*) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
  if (!trusted(conn)) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
  Line line;
  line.generation = g_access.generation();
  line.conn = conn;
  uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
  if (len == 0 || len > kMaxLine) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  if (ble_hs_mbuf_to_flat(ctxt->om, line.text, kMaxLine, &len) != 0) return BLE_ATT_ERR_UNLIKELY;
  line.len = len;
  line.text[len] = 0;
  // One command at a time, plus one waiting: the phone waits for each reply.
  if (xQueueSend(g_lines, &line, 0) != pdTRUE) return BLE_ATT_ERR_INSUFFICIENT_RES;
  return 0;
}

// Notifies `reply` and a closing NUL in pieces that fit the link's MTU, waiting
// for buffers when NimBLE runs out.
void send_reply(uint16_t conn, uint32_t generation, std::string reply) {
  reply.push_back('\0');
  const uint16_t mtu = ble_att_mtu(conn);
  const size_t chunk = mtu > 3 ? mtu - 3 : 20;
  for (size_t at = 0; at < reply.size();) {
    const size_t n = std::min(chunk, reply.size() - at);
    int rc = BLE_HS_ENOMEM;
    for (int tries = 0; tries < 200 && rc == BLE_HS_ENOMEM; ++tries) {
      if (generation != g_access.generation() || conn != g_conn.load()) return;
      os_mbuf* om = ble_hs_mbuf_from_flat(reply.data() + at, static_cast<uint16_t>(n));
      rc = om ? ble_gatts_notify_custom(conn, g_reply_handle, om) : BLE_HS_ENOMEM;  // frees om either way
      if (rc == BLE_HS_ENOMEM) vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (rc != 0) {
      ESP_LOGW(TAG, "reply not sent (%d)", rc);
      return;
    }
    at += n;
  }
}

void worker(void*) {
  Line line;
  for (;;) {
    if (xQueueReceive(g_lines, &line, portMAX_DELAY) != pdTRUE) continue;
    if (!g_access.allows(line.generation)) continue;
    // The same path as the serial console (port_console.cpp).
    ConsoleRequest* req = ConsoleRequest::create();
    std::string reply;
    if (!events::post(EventType::Console, line.text, line.len, line.generation, req)) {
      req->release();  // nobody will answer: drop the app task's share too
      reply = "@error device busy";
    } else if (!req->wait(kReplyWaitMs)) {
      reply = "@error device busy";
    } else {
      reply = req->reply();
    }
    req->release();
    // The final reply may leave after revocation, but only on this connection.
    send_reply(line.conn, line.generation, std::move(reply));
  }
}

void on_sync() {
  ble_hs_util_ensure_addr(0);
  ble_hs_id_infer_auto(0, &g_own_addr_type);
  g_synced = true;
  post(PhoneSample::Kind::Status);
  advertise();
  ble_relay_on_sync();
}

void on_reset(int reason) {
  ble_relay_on_reset();
  g_trusted = false;
  g_access.connection_changed();
  g_conn = kNone;
  if (g_pairing_conn != kNone) block_phones();
  g_pairing_conn = kNone;
  g_synced = false;
  ESP_LOGW(TAG, "Bluetooth host reset (%d)", reason);
}

void host_task(void*) {
  nimble_port_run();  // returns only after nimble_port_stop()
  nimble_port_freertos_deinit();
}

}  // namespace

bool phone_trusted(uint16_t conn) { return trusted(conn); }

bool PhoneLink::begin(const std::string& name) {
  {
    std::lock_guard<std::mutex> lock(g_name_mutex);
    g_name = name;
  }
  if (!load_pairing()) return false;
  g_erased = xSemaphoreCreateBinary();
  if (!g_erased) return false;
  g_lines = xQueueCreate(2, sizeof(Line));
  if (!g_lines || xTaskCreate(worker, "hg_phone", 4096, nullptr, 4, nullptr) != pdPASS) {
    ESP_LOGE(TAG, "out of memory for the phone link");
    return false;
  }
  const esp_err_t err = nimble_port_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Bluetooth didn't start: %s", esp_err_to_name(err));
    return false;
  }
  ble_hs_cfg.sync_cb = on_sync;
  ble_hs_cfg.reset_cb = on_reset;
  ble_hs_cfg.store_status_cb = ble_store_util_status_rr;  // a full store forgets the oldest phone
  // This device shows a passkey and the phone types it: LE Secure Connections
  // with protection against a man in the middle, keys kept for reconnecting.
  ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
  ble_hs_cfg.sm_bonding = 1;
  ble_hs_cfg.sm_mitm = 1;
  ble_hs_cfg.sm_sc = 1;
  ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

  make_uuid(g_service_uuid, 0x01);
  make_uuid(g_command_uuid, 0x02);
  make_uuid(g_reply_uuid, 0x03);
  make_uuid(g_relay_uuid, 0x04);
  g_chrs[0] = {};
  g_chrs[0].uuid = &g_command_uuid.u;
  g_chrs[0].access_cb = on_access;
  g_chrs[0].flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN;
  g_chrs[1] = {};
  g_chrs[1].uuid = &g_reply_uuid.u;
  g_chrs[1].access_cb = on_access;
  g_chrs[1].flags = BLE_GATT_CHR_F_NOTIFY;
  g_chrs[1].val_handle = &g_reply_handle;
  g_chrs[2] = {};
  g_chrs[2].uuid = &g_relay_uuid.u;
  g_chrs[2].access_cb = on_relay_access;
  g_chrs[2].flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN | BLE_GATT_CHR_F_NOTIFY;
  g_chrs[2].val_handle = &g_relay_handle;
  g_chrs[3] = {};
  g_svcs[0] = {};
  g_svcs[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
  g_svcs[0].uuid = &g_service_uuid.u;
  g_svcs[0].characteristics = g_chrs;
  g_svcs[1] = {};
  ble_svc_gap_init();
  ble_svc_gatt_init();
  int rc = ble_gatts_count_cfg(g_svcs);
  if (rc == 0) rc = ble_gatts_add_svcs(g_svcs);
  if (rc != 0) {
    ESP_LOGE(TAG, "can't register the phone service (%d)", rc);
    return false;
  }
  ble_store_config_init();
  g_store_delete = ble_hs_cfg.store_delete_cb;
  if (!g_store_delete) return false;
  ble_hs_cfg.store_delete_cb = checked_delete;
  ble_npl_event_init(&g_update_ev, on_update, nullptr);
  ble_npl_event_init(&g_forget_ev, on_forget, nullptr);
  ble_npl_event_init(&g_relay_ev, on_relay, nullptr);
  if (ble_npl_callout_init(&g_drop, nimble_port_get_dflt_eventq(), on_drop, nullptr) != 0) return false;
  nimble_port_freertos_init(host_task);
  g_started = true;
  ESP_LOGI(TAG, "Bluetooth ready");
  return true;
}

bool PhoneLink::open_pairing() {
  if (!g_started || !g_synced || g_erase.failed()) return false;
  if (g_access.revoked()) {
    if (g_conn.load() != kNone || !g_erase.cleared()) return false;
    g_access.resume_pairing();
  }
  g_access.open_window();
  ESP_LOGI(TAG, "pairing open");
  schedule(&g_update_ev);
  return true;
}

void PhoneLink::close_pairing() {
  if (!g_started || !g_access.close_window()) return;
  ESP_LOGI(TAG, "pairing closed");
  schedule(&g_update_ev);
}

bool PhoneLink::take_pairing_interruption() { return g_access.take_interruption(); }
bool PhoneLink::current_pairing(uint32_t window) { return g_access.accepts_result(window); }
bool PhoneLink::current_generation(uint32_t generation) { return g_access.current(generation); }
bool PhoneLink::allows_command(uint32_t generation) { return g_access.allows(generation); }

bool PhoneLink::forget() {
  // Commit before revoking live access. A concurrent pairing outcome can
  // clear its own marker, never this one. Only a verified erase clears both.
  if (g_pair_store_open) mark_pending("forget", true);
  ble_relay_revoke();
  g_access.revoke();
  g_trusted = false;
  g_erase.begin();  // invalidate any prior success even if the host is unavailable
  if (!g_started || !g_synced || g_erase.failed()) return false;
  schedule(&g_forget_ev);
  // The app is the only caller. A timed-out completion must never satisfy
  // another request, nor can an empty RAM store prove a failed NVS erase.
  if (xSemaphoreTake(g_erased, pdMS_TO_TICKS(1500)) != pdTRUE) g_erase.fail();
  return g_erase.cleared();
}

void PhoneLink::set_name(const std::string& name) {
  {
    std::lock_guard<std::mutex> lock(g_name_mutex);
    g_name = name;
  }
  if (g_started) schedule(&g_update_ev);
}

bool PhoneLink::ready() const { return !g_access.revoked() && g_conn.load() != kNone && g_trusted.load(); }

void PhoneLink::set_relay_wanted(bool wanted) {
  if (g_relay_wanted.exchange(wanted) == wanted || !g_started) return;
  schedule(&g_relay_ev);
}

void PhoneLink::nudge_relay() {
  if (g_started) schedule(&g_relay_ev);
}

#endif  // CONFIG_BT_NIMBLE_ENABLED

}  // namespace hgp
