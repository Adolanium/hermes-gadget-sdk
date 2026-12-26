// Station changes run on the app task. IDF callbacks only post link events.
#include "port.hpp"
#include "hg/i18n.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "sdkconfig.h"
#include "lwip/inet.h"
#include "link_diag.hpp"

namespace hgp {
namespace {
uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
esp_netif_t* station() { return esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"); }
std::atomic<int> g_lost_reason{0};  // of the last disconnect event
}

void Wifi::begin(NvsStorage& storage, bool radio_powered) {
  storage_ = &storage;
  fast_.load(storage.get(hg::WifiFastJoin::kStorageKey));
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  if (!radio_powered) {
    ESP_LOGE("hg.wifi", "Wi-Fi off: the radio has no power");
    return;
  }
  esp_netif_create_default_wifi_sta();
  esp_netif_create_default_wifi_ap();
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init));
  // Credentials remain in our NVS store until a phone setup succeeds.
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &Wifi::on_event, this));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &Wifi::on_event, this));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
#if CONFIG_PM_ENABLE
  if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "hg-wifi-join", &attempt_lock_) != ESP_OK) attempt_lock_ = nullptr;
#endif
  ESP_ERROR_CHECK(esp_wifi_start());
  radio_ = true;
}

void Wifi::hold_while_attempting() {
  const bool want = retry_.attempting() || look_ != Look::None;
  if (!attempt_lock_ || want == attempt_held_) return;
  attempt_held_ = want;
  // Tell the touch task first, so it is back on its INT edge before the chip stays awake.
  if (want) {
    EspSystem::set_sleep_held(true);
    esp_pm_lock_acquire(attempt_lock_);
  } else {
    esp_pm_lock_release(attempt_lock_);
    EspSystem::set_sleep_held(false);
  }
}

void Wifi::retry_now() {
  if (!radio_) return;
  retry_.retry_now(now_ms());
}

bool Wifi::configure(const std::string& ssid, const std::string& password, const hg::WifiFastAp* aim,
                     uint8_t channel) {
  if (ssid.empty() || ssid.size() > 32 || password.size() > 64) return false;
  wifi_config_t cfg = {};
  std::memcpy(cfg.sta.ssid, ssid.data(), ssid.size());
  std::memcpy(cfg.sta.password, password.data(), password.size());
  cfg.sta.threshold.authmode = password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
  cfg.sta.pmf_cfg.capable = true;
  // Asked for when joining; only max modem sleep uses it (wifi_power.hpp).
  cfg.sta.listen_interval = hg::WifiPowerSave::kListenInterval;
  if (aim) {
    // The access point that last worked, on its channel: no scan first (wifi_fast.hpp).
    cfg.sta.bssid_set = true;
    std::memcpy(cfg.sta.bssid, aim->bssid, sizeof(cfg.sta.bssid));
    cfg.sta.channel = aim->channel;
  } else {
    cfg.sta.channel = channel;  // where the driver's own scan starts; 0: no hint
  }
  if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK) return false;
  ssid_ = ssid;
  password_ = password;
  aimed_ = aim != nullptr;
#if CONFIG_HG_WIFI_REUSE_IP
  // Opt-in: take the last lease as a static address and skip DHCP on a fast join.
  // Every other join, and the fallback after a failed fast one, uses DHCP.
  esp_netif_t* sta = station();
  const esp_err_t stopped = sta && aim && aim->has_lease() ? esp_netif_dhcpc_stop(sta) : ESP_FAIL;
  if (stopped == ESP_OK || stopped == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
    esp_netif_ip_info_t info = {};
    info.ip.addr = aim->ip;
    info.netmask.addr = aim->netmask;
    info.gw.addr = aim->gateway;
    if (esp_netif_set_ip_info(sta, &info) == ESP_OK) {
      static_ip_ = true;
      if (aim->dns) {
        esp_netif_dns_info_t dns = {};
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        dns.ip.u_addr.ip4.addr = aim->dns;
        esp_netif_set_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns);
      }
    } else {
      esp_netif_dhcpc_start(sta);
    }
  } else if (sta && static_ip_) {
    static_ip_ = false;
    esp_netif_dhcpc_start(sta);
  }
#endif
  return true;
}

void Wifi::remember_ap() {
  wifi_ap_record_t ap = {};
  if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;
  hg::WifiFastAp seen;
  seen.ssid = ssid_;
  std::memcpy(seen.bssid, ap.bssid, sizeof(seen.bssid));
  seen.channel = ap.primary;
  esp_netif_t* sta = station();
  esp_netif_ip_info_t ip = {};
  if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK) {
    seen.ip = ip.ip.addr;
    seen.netmask = ip.netmask.addr;
    seen.gateway = ip.gw.addr;
  }
  esp_netif_dns_info_t dns = {};
  if (sta && esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK && dns.ip.type == ESP_IPADDR_TYPE_V4)
    seen.dns = dns.ip.u_addr.ip4.addr;
  if (auto record = fast_.joined(seen)) storage_->set(hg::WifiFastJoin::kStorageKey, *record);
}

void Wifi::forget_unsaved_ap() {
  // The network was forgotten: so is where its access point was.
  const auto& cached = fast_.cached();
  if (!cached || cached->ssid == CONFIG_HG_DEFAULT_WIFI_SSID || networks_.find(cached->ssid) < networks_.size()) return;
  if (fast_.forget()) storage_->erase(hg::WifiFastJoin::kStorageKey);
}

void Wifi::leave() {
  // Either posts a disconnect event, which isn't the next attempt's failure.
  const bool busy = link_up_ || (retry_.attempting() && !scanning_);
  fast_.failed();  // nor is the next attempt the quick one
  configured_ = false;
  if (scanning_ || look_ != Look::None) esp_wifi_scan_stop();
  scanning_ = false;
  look_ = Look::None;
  scan_misses_ = 0;
  retry_.connected();  // nothing pending until the next join is under way
  hold_while_attempting();
  wifi_ap_record_t ap = {};
  leaving_ = busy || esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  esp_wifi_disconnect();
  link_up_ = false;
  ssid_.clear();
  password_.clear();
}

void Wifi::search() {
  const bool stopped = scanning_ || look_ != Look::None;
  leave();
  configured_ = true;
  events::post(EventType::NetDown, "Joining Wi-Fi", 13);
  const uint32_t now = now_ms();
  retry_.started(now);
  // A stopped scan still reports, with nothing in it: let that pass before the next one.
  if (stopped) retry_.start_failed(now);
  else attempt(now);
  hold_while_attempting();
}

void Wifi::join(const std::string& ssid, const std::string& password) {
  leave();
  if (ssid.empty() || ssid.size() > 32 || password.size() > 64) {
    events::post(EventType::NetDown, "Wi-Fi not configured", 20);
    return;
  }
  if (!configure(ssid, password, fast_.aim(ssid))) return;
  ESP_LOGI("hg.wifi", "joining %s", ssid.c_str());
  configured_ = true;
  events::post(EventType::NetDown, "Joining Wi-Fi", 13);
  say_joining();
  retry_.started(now_ms());
  if (esp_wifi_connect() != ESP_OK) retry_.start_failed(now_ms());
  hold_while_attempting();
}

void Wifi::reconfigure(bool first) {
  if (!radio_) return;
  save_failed_ = false;  // this join uses saved settings, not the rejected trial
  list_saved_ = false;
  if (joining_ && http_) {  // the page's join ends here, also when the list changed over USB meanwhile
    std::lock_guard<std::mutex> lock(setup_mutex_);
    setup_state_ = "failed";
    accepting_setup_ = true;
  }
  joining_ = false;
  candidate_ = {};
  networks_ = hg::WifiNetworks::load(*storage_);
  if (networks_.dirty()) networks_.save(*storage_);
  forget_unsaved_ap();
  if (networks_.size() > 1 && !first) {
    pick_.reset(networks_.size());
    search();
    return;
  }
  pick_.reset(networks_.size(), 0);
  // With nothing saved, the network built into the firmware (if any).
  const std::string ssid = networks_.empty() ? CONFIG_HG_DEFAULT_WIFI_SSID : networks_.all()[0].ssid;
  const std::string pass = networks_.empty() ? CONFIG_HG_DEFAULT_WIFI_PASSWORD : networks_.all()[0].password;
  auto_setup_ = ssid.empty() && !auto_setup_tried_;
  join(ssid, pass);
}

void Wifi::networks_changed(bool first) {
  if (!radio_) return;
  if (http_) outdate_setup_page();
  networks_ = hg::WifiNetworks::load(*storage_);
  if (networks_.dirty()) networks_.save(*storage_);
  forget_unsaved_ap();
  const size_t at = networks_.find(ssid_);
  // The network built into the firmware isn't in the list; saving another one leaves it alone.
  const bool still_saved = at < networks_.size() ? networks_.all()[at].password == password_
                                                 : ssid_ == CONFIG_HG_DEFAULT_WIFI_SSID;
  if (!save_failed_ && link_up_ && still_saved && (!first || at == 0)) pick_.reset(networks_.size(), at);
  else reconfigure(first);
}

void Wifi::say_joining() {
  const std::string text = "Joining " + hg::i18n::fold_to_font(ssid_);
  events::post(EventType::NetDown, text.data(), text.size());
}

// Kept for `diag` and `wifi list`. The line that the link was lost doesn't name the network.
void Wifi::join_failed(const std::string& why) {
  ESP_LOGW("hg.wifi", "joining %s failed: %s", ssid_.c_str(), why.c_str());
  fails_.failed(ssid_, why, now_ms());
}

void Wifi::disconnected() {
  wait_disconnect_ = false;
  const bool lost = link_up_;
  link_up_ = false;
  if (look_ != Look::None) {
    look_ = Look::None;
    esp_wifi_scan_stop();
  }
  // Our own leave(), or a link that went while a scan already looks for the next: no attempt failed.
  if (leaving_ || scanning_) {
    leaving_ = false;
    if (retry_.attempting() && !scanning_) say_joining();  // over this event's "Wi-Fi lost"
  } else if (configured_) {
    if (fast_.failed()) {
      // The fast join didn't work: join normally at once, without counting it against
      // the network or lengthening the battery backoff.
      ESP_LOGI("hg.wifi", "quick join of %s failed, joining normally", ssid_.c_str());
      retry_.lost(now_ms(), false);
      retry_.retry_now(now_ms());
    } else {
      if (!lost) {
        pick_.failed(now_ms());
        if (!joining_) join_failed(hg::WifiFails::reason(g_lost_reason));  // not phone setup's new password
      }
      retry_.lost(now_ms(), on_battery && on_battery());
    }
  }
  hold_while_attempting();
}

bool Wifi::connected(hg::App& app) {
  if (save_failed_ || !configured_ || (joining_ && wait_disconnect_)) return false;
  // An IP event from the rejected trial can arrive after a saved join starts.
  wifi_ap_record_t ap = {};
  if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK ||
      std::strncmp(reinterpret_cast<const char*>(ap.ssid), ssid_.c_str(), sizeof(ap.ssid)) != 0) return false;
  retry_.connected();
  pick_.connected();
  fails_.joined(ssid_);
  hold_while_attempting();
  if (!link_up_) {  // not a renewed lease
    return_.looked(now_ms());
    reach_.joined(now_ms());
    answers_at_join_ = app.server_answers();
  }
  link_up_ = true;
  leaving_ = false;
  scan_misses_ = 0;
  remember_ap();
  if (!joining_ && networks_.joined(ssid_)) networks_.save(*storage_);
  if (!joining_) return true;
  const bool saved = app.save_wifi_setup(candidate_);
  candidate_ = {};
  joining_ = false;
  if (!saved) {
    // Do not use a previous Hermes endpoint on the trial network. Keep the portal
    // available for another submission and reload storage when the owner closes it.
    save_failed_ = true;
    link_up_ = false;
    configured_ = false;
    esp_wifi_disconnect();
    std::lock_guard<std::mutex> lock(setup_mutex_);
    setup_state_ = "save_failed";
    accepting_setup_ = true;
    return false;
  }
  networks_ = hg::WifiNetworks::load(*storage_);
  pick_.reset(networks_.size(), networks_.find(ssid_));
  setup_status("connected");
  close_at_ = now_ms() + 10000;
  esp_netif_ip_info_t station{};
  auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (sta && esp_netif_get_ip_info(sta, &station) == ESP_OK &&
      (station.ip.addr & station.netmask.addr) == (inet_addr("192.168.4.1") & station.netmask.addr))
    app.close_wifi_setup();
  return true;
}

void Wifi::list_networks(const hg::App& app) {
  auto list = hg::json::Value::object();
  app.add_wifi_networks(list);
  std::lock_guard<std::mutex> lock(setup_mutex_);
  setup_list_ = list["networks"];
}

void Wifi::provision(hg::App& app, const hg::WifiCredentials& credentials) {
  if (!radio_) return;
  if (!http_ || joining_) return;
  if (!credentials.ssid[0]) {  // a new list and nothing to try: this connection stays until setup closes
    const bool saved = app.save_wifi_setup(credentials);
    if (saved) {
      networks_ = hg::WifiNetworks::load(*storage_);
      pick_.reset(networks_.size(), networks_.find(ssid_));
      list_saved_ = true;
      list_networks(app);
      outdate_setup_page(true);  // setup stays open for another save
      return;
    }
    std::lock_guard<std::mutex> lock(setup_mutex_);
    setup_state_ = "save_failed";
    accepting_setup_ = true;
    return;
  }
  save_failed_ = false;
  candidate_ = credentials;
  wifi_ap_record_t ap = {};
  wait_disconnect_ = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  joining_ = true;
  trial_at_ = now_ms();
  setup_status("joining");
  join(candidate_.ssid, candidate_.password);
}

void Wifi::tick(hg::App& app, uint32_t now) {
  if (!radio_) return;
  if (closing_ap_ && static_cast<int32_t>(now - retry_close_at_) >= 0) {
    closing_ap_ = esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK;
    retry_close_at_ = now + 2000;
  }
  if (auto_setup_) {
    auto_setup_ = false;
    auto_setup_tried_ = true;
    app.start_wifi_setup();
  }
  if (joining_ && now - trial_at_ >= 30000) {
    reconfigure();
  }
  if (http_ && (static_cast<int32_t>(now - setup_until_) >= 0 ||
                (close_at_ && static_cast<int32_t>(now - close_at_) >= 0))) app.close_wifi_setup();
  if (http_ && now - setup_listed_at_ >= 1000) {
    setup_listed_at_ = now;
    list_networks(app);
  }
  const bool running = retry_.attempting();
  if (configured_ && (joining_ || !list_saved_) && retry_.due(now)) {
    if (running) {  // due with one still running: it gave no answer
      if (scanning_) {
        ++scan_misses_;
        scanning_ = false;
        esp_wifi_scan_stop();
        retry_.start_failed(now);  // as in search()
      } else {
        if (!fast_.failed()) {
          pick_.failed(now);
          wifi_ap_record_t ap = {};
          if (!joining_) join_failed(esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? "no IP address in 20 s" : "no answer in 20 s");
        }
        leaving_ = false;
        // A scan can't start while the station is still trying.
        if (!joining_ && pick_.should_scan()) esp_wifi_disconnect();
      }
    }
    if (retry_.attempting()) attempt(now);
  }
  look_around(app, now);
  hold_while_attempting();
  apply_power_save(now, app);
}

void Wifi::look_around(hg::App& app, uint32_t now) {
  if (look_ != Look::None && now - look_at_ >= hg::WifiRetry::kAttemptTimeoutMs) {
    esp_wifi_scan_stop();  // never finished
    end_look(now);
  }
  if (!link_up_ || joining_ || networks_.size() < 2) {
    app.set_wifi_wait("", hg::WifiReach::kQuiet);
    return;
  }
  reach_.tick(now, app.server_answers() != answers_at_join_, http_ || !app.awaiting_hermes());
  app.set_wifi_wait(ssid_, reach_.says(now));
  if (look_ != Look::None || http_ || !app.can_change_network()) return;
  const size_t at = pick_.current();
  if (reach_.due(now)) look_ = Look::Other;
  else if (at != hg::WifiPick::kNone && at > 0 && return_.due(now, on_battery && on_battery(), app.used_at()))
    look_ = Look::Better;
  else return;
  look_at_ = now;
  wifi_scan_config_t scan = {};
  if (esp_wifi_scan_start(&scan, false) != ESP_OK) end_look(now);
}

// Stays on this network. A look for any other one that didn't get to choose comes again soon.
void Wifi::end_look(uint32_t now) {
  if (look_ == Look::Other) reach_.later(now);
  if (look_ != Look::Check) return_.looked(now);
  look_ = Look::None;
}

void Wifi::check() {
  if (look_ == Look::Better) look_ = Look::Check;  // the scan that runs will do
  if (!radio_ || joining_ || http_ || scanning_ || look_ != Look::None) return;
  if (!link_up_) {  // the next attempt scans
    retry_now();
    return;
  }
  wifi_scan_config_t scan = {};
  if (esp_wifi_scan_start(&scan, false) != ESP_OK) return;
  look_ = Look::Check;
  look_at_ = now_ms();
  hold_while_attempting();
}

hg::WifiView Wifi::view(const std::vector<std::string>& names) const {
  using State = hg::WifiPlace::State;
  constexpr uint32_t kFreshMs = 5 * 60 * 1000;  // an older scan says nothing about now
  const uint32_t now = now_ms();
  const bool fresh = scanned_ && now - seen_at_ < kFreshMs;
  hg::WifiView out;
  out.checking = scanning_ || look_ != Look::None;
  if (scanned_) out.scan_s = static_cast<int>((now - seen_at_) / 1000);
  for (const auto& name : names) {
    hg::WifiPlace place;
    wifi_ap_record_t ap = {};
    if (link_up_ && name == ssid_) {
      place.state = State::Connected;
      if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) place.rssi = ap.rssi;
    } else if (name == ssid_ && retry_.attempting() && !scanning_) {
      place.state = State::Joining;
    } else if (pick_.passed_over(networks_.find(name), now)) {
      place.state = State::PassedOver;
    } else if (fresh) {
      place.state = State::Away;
      for (const auto& s : seen_)
        if (s.first == name) place = {State::InRange, s.second};
    }
    if (const auto* fail = fails_.of(name)) {
      place.error = fail->why;
      place.error_s = (now - fail->at) / 1000;
    }
    out.places.push_back(place);
  }
  return out;
}

void Wifi::next_network() {
  if (!link_up_ || joining_ || networks_.size() < 2) return;
  ESP_LOGI("hg.wifi", "leaving %s: the next network was asked for", ssid_.c_str());
  pick_.pass_over(now_ms());
  search();
}

void Wifi::move_to(size_t index, uint8_t channel, bool fast) {
  leave();
  pick_.take(index);
  configured_ = true;
  events::post(EventType::NetDown, "Joining Wi-Fi", 13);
  retry_.started(now_ms());
  try_network(index, channel, fast);
  hold_while_attempting();
}

bool Wifi::jump(const std::string& ssid) {
  const size_t at = networks_.find(ssid);
  if (!radio_ || joining_ || http_ || at == networks_.size()) return false;
  if (link_up_ && ssid == ssid_) return true;
  ESP_LOGI("hg.wifi", "joining %s: asked for by name", ssid.c_str());
  fails_.joined(ssid);  // what is said next is about this try
  pick_.ask(at);
  move_to(at, 0, false);
  if (!retry_.attempting()) fails_.failed(ssid, "could not start", now_ms());
  return true;
}

std::vector<std::string> Wifi::saved_names() const {
  std::vector<std::string> names;
  for (const auto& w : networks_.all()) names.push_back(w.ssid);
  return names;
}

void Wifi::attempt(uint32_t now) {
  scanning_ = false;
  // Not while a phone setup tries its network.
  if (!joining_ && pick_.should_scan()) {
    if (scan_misses_ < 2) {
      wifi_scan_config_t scan = {};
      scanning_ = esp_wifi_scan_start(&scan, false) == ESP_OK;  // scan_done() makes the attempt
      if (scanning_) return;
      ++scan_misses_;
      retry_.start_failed(now);
      return;
    }
    scan_misses_ = 0;
    try_network(pick_.choose(saved_names(), {}, now), 0, false);  // no scan to go by: the next in turn
    return;
  }
  // Leaving the network built into the firmware for the only saved one.
  if (!joining_ && networks_.size() == 1 && ssid_ != networks_.all()[0].ssid) {
    pick_.reset(1, 0);
    try_network(0, 0, false);
    return;
  }
  // Fast while the last access point hasn't failed since the last join; otherwise drop the aim.
  const hg::WifiFastAp* aim = joining_ ? nullptr : fast_.aim(ssid_);
  if ((aim || aimed_) && !configure(ssid_, password_, aim)) {
    retry_.start_failed(now);
    return;
  }
  say_joining();
  if (esp_wifi_connect() != ESP_OK) retry_.start_failed(now);
}

void Wifi::scan_done(const hg::App& app) {
  uint16_t found = 0;
  esp_wifi_scan_get_ap_num(&found);
  const Look look = look_;
  if ((!scanning_ && look == Look::None) || !configured_ || joining_ || list_saved_ || networks_.empty()) {
    look_ = Look::None;
    esp_wifi_clear_ap_list();
    return;
  }
  scanning_ = false;
  scan_misses_ = 0;
  // Every access point, one record at a time: a weak saved network can be far down a long list.
  const std::vector<std::string> saved = saved_names();
  struct Best {
    int8_t rssi = -128;
    uint8_t channel = 0;
    bool cached = false;  // it is the access point last joined
  };
  std::vector<Best> best(saved.size());
  const auto& cached = fast_.cached();
  wifi_ap_record_t ap;
  while (esp_wifi_scan_get_ap_record(&ap) == ESP_OK) {
    const char* name = reinterpret_cast<const char*>(ap.ssid);
    const size_t at = networks_.find(std::string_view(name, strnlen(name, sizeof(ap.ssid))));
    if (at == networks_.size()) continue;
    if (best[at].channel && ap.rssi <= best[at].rssi) continue;
    best[at].rssi = ap.rssi;
    best[at].channel = ap.primary;
    best[at].cached = cached && cached->ssid == saved[at] && !std::memcmp(cached->bssid, ap.bssid, sizeof(ap.bssid));
  }
  esp_wifi_clear_ap_list();
  std::vector<hg::WifiPick::Seen> seen;
  for (size_t i = 0; i < saved.size(); ++i)
    if (best[i].channel) seen.push_back({saved[i], best[i].rssi});
  const uint32_t now = now_ms();
  seen_.clear();
  for (const auto& s : seen) seen_.emplace_back(std::string(s.ssid), s.rssi);
  seen_at_ = now;
  scanned_ = true;
  size_t next = hg::WifiPick::kNone;
  if (look != Look::None) {
    std::string where;
    for (size_t i = 0; i < saved.size(); ++i)
      where += (i ? ", " : "") + saved[i] + (best[i].channel ? " " + std::to_string(best[i].rssi) + " dBm" : " not seen");
    ESP_LOGI("hg.wifi", "scan saw %u networks: %s", static_cast<unsigned>(found), where.c_str());
    end_look(now);
    // Something may have started meanwhile: then the next look decides.
    if (!link_up_ || http_ || !app.can_change_network(look == Look::Check)) return;
    next = look == Look::Other ? pick_.other(saved, seen, now, reach_.again()) : pick_.better(saved, seen, now);
    if (next == hg::WifiPick::kNone) {
      if (look == Look::Other) reach_.alone(now);
      return;
    }
    ESP_LOGI("hg.wifi", "leaving %s for %s: %s", ssid_.c_str(), saved[next].c_str(),
             look == Look::Other ? "no way to Hermes here" : "it comes first");
    if (look == Look::Other) pick_.pass_over(now);
    move_to(next, best[next].channel, best[next].cached);
    return;
  }
  next = pick_.choose(saved, seen, now);
  if (next < saved.size())
    ESP_LOGI("hg.wifi", "scan saw %u networks, trying %s (%s)", static_cast<unsigned>(found), saved[next].c_str(),
             best[next].channel ? "in range" : "not seen");
  try_network(next, next < saved.size() ? best[next].channel : 0, next < saved.size() && best[next].cached);
}

void Wifi::try_network(size_t index, uint8_t channel, bool fast) {
  const uint32_t now = now_ms();
  if (index >= networks_.size()) {
    retry_.start_failed(now);
    return;
  }
  const hg::WifiNetwork& next = networks_.all()[index];
  if (!configure(next.ssid, next.password, fast ? fast_.aim(next.ssid) : nullptr, channel)) {
    retry_.start_failed(now);
    return;
  }
  say_joining();
  if (esp_wifi_connect() != ESP_OK) retry_.start_failed(now);
}

void Wifi::apply_power_save(uint32_t now, const hg::App& app) {
  // Modem sleep only on battery and outside a turn, deeper while dozing quietly
  // (wifi_power.hpp) unless `wifi_deep_sleep` is off; a board without a battery
  // reading counts as plugged in.
  const auto want = power_save_.change(now, [this] { return on_battery && on_battery(); }, app.in_turn(),
                                       app.dozing() && app.wifi_deep_sleep(), app.traffic_at());
  if (!want) return;
  static constexpr wifi_ps_type_t kMode[] = {WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM};
  if (esp_wifi_set_ps(kMode[static_cast<int>(*want)]) != ESP_OK) return;
  power_save_.applied(*want);
  ESP_LOGI("hg.wifi", "power save: %s", hg::wifi_sleep_name(*want));
}

void Wifi::on_event(void*, const char* base, int32_t id, void* data) {
  static uint32_t association = 0;  // written only on the ESP event loop
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    events::post(EventType::WifiStarted);
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
    events::post(EventType::WifiScanDone);
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    ++association;  // independent of the best-effort queue post below
    auto* info = static_cast<wifi_event_sta_disconnected_t*>(data);
    g_lost_reason = info ? info->reason : 0;
    // "Wi-Fi lost (reason 200 beacon timeout, rssi -78)": the reason and the signal when it went.
    const std::string detail = hg::link::wifi_lost(info ? info->reason : 0, info ? info->rssi : 0);
    ESP_LOGW("hg.wifi", "%s", detail.c_str());
    events::post(EventType::WifiDisconnected, detail.data(), detail.size());
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    const auto* got = static_cast<ip_event_got_ip_t*>(data);
    char detail[32];
    std::snprintf(detail, sizeof(detail), IPSTR, IP2STR(&got->ip_info.ip));
    ESP_LOGI("hg.wifi", "connected, ip %s", detail);
    events::post(EventType::NetUp, detail, std::strlen(detail), association);
  }
}

}  // namespace hgp
