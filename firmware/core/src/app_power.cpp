#include "hg/app.hpp"
#include "hg/battery.hpp"

#include <algorithm>
#include <cstdlib>

namespace hg {
namespace {

constexpr int kDownZ = -700, kDownTiltMg = 500, kUpZ = -300;
constexpr uint32_t kFaceDownMs = 800, kFaceUpMs = 300;
constexpr uint32_t kMotionStaleMs = 2000;
constexpr int kClockPercent = 100;
constexpr uint32_t kBatteryAlertMs = 10000;
constexpr int kBatteryAlertRearm = 5;
constexpr Tone kLowBatteryTones[] = {{880, 120, 80, 8000}, {660, 160, 0, 8000}};
constexpr uint32_t kChargingNoticeMs = 5000;
constexpr Tone kChargingTones[] = {{660, 80, 20, 8000}, {990, 140, 0, 8000}};
constexpr Tone kChargedTones[] = {{784, 140, 40, 7000}, {1046, 240, 0, 7000}};
constexpr uint8_t kChargeEndReads = 3;

uint32_t s_last_flick_ms = 0;
int16_t s_prev_x = 0, s_prev_y = 0, s_prev_z = 0;
bool s_has_prev_motion = false;
bool s_home_clock_booted = false;

}  // namespace

bool App::battery_is_estimated() const {
  if (!power_status_ || power_status_->battery_present == false) return false;
  const auto& p = *power_status_;
  return !p.battery_percent && battery_estimate_enabled_ && p.battery_mv &&
         *p.battery_mv >= 2000 && *p.battery_mv <= 4500;
}

std::optional<uint8_t> App::display_battery_percent() const {
  if (!power_status_ || power_status_->battery_present == false) return std::nullopt;
  if (power_status_->battery_percent) return power_status_->battery_percent;
  if (battery_is_estimated()) return estimate_liion_curve_percent(*power_status_->battery_mv);
  return std::nullopt;
}

void App::apply_backlight() {
  if (!hal_.display || !hal_.display->info().has_backlight) return;
  int level = brightness_;
  if (clock_showing_) level = std::min(level, std::max(5, brightness_ * kClockPercent / 100));
  if (display_dimmed_) level = std::min(level, 10);
  if (display_sleeping_ || face_down_) level = 0;
  hal_.display->set_backlight(static_cast<uint8_t>(level));
}

bool App::wake_display() {
  if (face_down_) {
    set_dozing(false);
    return true;
  }
  activity_at_ = now();
  const bool sleeping = display_sleeping_;
  const bool was_clock = clock_showing_;
  clock_showing_ = false;
  if (display_dimmed_ || sleeping || was_clock) {
    if (sleeping && reply_unread_ && mode_ == Mode::Idle && !reply_.empty()) {
      reply_until_ = now() + kReplyLingerMs;
      scroll_ = 0;
      page_at_ = now() + page_dwell_ms();
    }
    display_dimmed_ = display_sleeping_ = false;
    on_battery_ = false;
    set_dozing(false);
    apply_backlight();
    if (ui_) ui_->invalidate();
    update_model();
  }
  return sleeping;
}

void App::set_dozing(bool dozing) {
  if (dozing == dozing_) return;
  dozing_ = dozing;
  if (hal_.system) hal_.system->set_dozing(dozing);
}

void App::on_power_key() {
  if (!hal_.display || !hal_.display->info().has_backlight) return;
  if (!display_sleeping_ && !display_dimmed_) mark_reply_read();
  close_notices_for_input();
  if (display_sleeping_ || display_dimmed_) {
    wake_display();
    return;
  }
  if (profile_picker_open()) {
    dismiss_overlay();
    activity_at_ = now();
    update_model();
    return;
  }
  if (settings_open()) {
    close_settings();
    activity_at_ = now();
    return;
  }
  if (overlay_ != Overlay::None) {
    dismiss_overlay();
    update_model();
  }
  display_sleeping_ = true;
  apply_backlight();
}

bool App::menu_open() const {
  return overlay_ == Overlay::Profiles || overlay_ == Overlay::Dashboard || overlay_ == Overlay::Widgets;
}

bool App::screen_busy() const {
  return mode_ != Mode::Idle || speaking() || talk_held_ || cancel_held_ || prompt_showing() ||
         !wifi_setup_text_.empty() || phone_pairing_ || camera_open_ || ota_busy() || ota_ == Ota::Restarting ||
         (overlay_ != Overlay::None && !menu_open()) || battery_alert_;
}

void App::battery_alert_check() {
  if (!battery_alert_levels_[0] || !power_status_) return;
  const auto percent = display_battery_percent();
  if (!percent) return;
  const auto& p = *power_status_;
  const auto rearm = [&] {
    while (battery_alert_spent_ && *percent >= battery_alert_spent_ + kBatteryAlertRearm) {
      uint8_t next = 0;
      for (uint8_t level : battery_alert_levels_)
        if (level > battery_alert_spent_ && (!next || level < next)) next = level;
      battery_alert_spent_ = next;
    }
  };
  if (p.external_power == true || p.charging == true) {
    if (battery_is_estimated()) battery_rearm_pending_ = true;
    else rearm();
    if (battery_alert_) dismiss_battery_alert();
    return;
  }
  if (p.external_power != false) return;
  if (battery_rearm_pending_) {
    battery_rearm_pending_ = false;
    rearm();
  }
  uint8_t crossed = 0;
  for (uint8_t level : battery_alert_levels_)
    if (level && *percent <= level) crossed = level;
  if (!crossed || (battery_alert_spent_ && crossed >= battery_alert_spent_)) return;
  if (battery_alert_ || face_down_ || alarm_ || phase_ == Phase::Boot || settings_open() || screen_busy()) return;
  battery_alert_spent_ = crossed;
  battery_alert_ = crossed;
  battery_alert_percent_ = *percent;
  battery_alert_until_ = now() + kBatteryAlertMs;
  log(LogLevel::Info, "low battery alert: " + std::to_string(*percent) + "%");
  wake_display();
  if (ui_) ui_->invalidate();
  update_model();
  if (battery_alert_sound_) play_tones(kLowBatteryTones, sizeof(kLowBatteryTones) / sizeof(kLowBatteryTones[0]));
}

bool App::play_tones(const Tone* tones, size_t count) {
  if (!hal_.speaker || in_stream_ >= 0 || speaking() || hal_.speaker->busy() || mode_ != Mode::Idle || alarm_ ||
      face_down_)
    return false;
  const auto pcm = synth_tones(tones, count, profile_.speaker_rate, kToneLeadMs);
  if (pcm.empty() || !hal_.speaker->begin(profile_.speaker_rate)) return false;
  hal_.speaker->write(pcm.data(), pcm.size());
  hal_.speaker->end();
  return true;
}

void App::mark_reply_read() {
  if (!model_.hero && (model_.screen == Screen::Responding || model_.screen == Screen::Ready)) reply_unread_ = false;
}

void App::close_notices_for_input() {
  if (battery_alert_) dismiss_battery_alert();
  if (power_notice_ != PowerNotice::None) dismiss_charging_notice(false);
}

bool App::show_power_notice(PowerNotice notice) {
  if (!hal_.display || face_down_ || alarm_ || settings_open() || screen_busy()) return false;
  charging_notice_darkens_ = (display_sleeping_ && !screen_timeout_ms_) ||
                             (power_notice_ != PowerNotice::None && charging_notice_darkens_);
  power_notice_ = notice;
  charging_notice_until_ = now() + kChargingNoticeMs;
  wake_display();
  if (ui_) ui_->invalidate();
  update_model();
  return true;
}

void App::charged_check() {
  if (!power_status_) return;
  if (plugged_ != true) {
    reset_charge();
    return;
  }
  if (charged_done_ || phase_ == Phase::Boot) return;
  const auto& p = *power_status_;
  const auto percent = display_battery_percent();
  const bool gauge = percent && !battery_is_estimated();
  if (p.charging == true) {
    charge_seen_ = true;
    charge_stopped_reads_ = 0;
  } else if (p.charging == false && charge_seen_ && charge_stopped_reads_ < kChargeEndReads) {
    ++charge_stopped_reads_;
  }
  if (gauge && *percent < 100) below_full_seen_ = true;
  const bool ended = charge_seen_ && charge_stopped_reads_ >= kChargeEndReads;
  const bool reached = gauge && *percent >= 100 && below_full_seen_ && (charge_seen_ || !p.charging.has_value());
  if (!ended && !reached) return;
  if (charged_notice_enabled_ && !show_power_notice(PowerNotice::Charged)) return;
  const bool chimed = charged_sound_ && play_tones(kChargedTones, sizeof(kChargedTones) / sizeof(kChargedTones[0]));
  if (!charged_notice_enabled_ && charged_sound_ && !chimed) return;
  charged_done_ = true;
}

void App::note_supply(std::optional<bool> plugged) {
  const bool plugged_in = plugged == true && plugged_ == false;
  if (plugged != plugged_) reset_charge();
  plugged_ = plugged;
  if (!plugged_in || phase_ == Phase::Boot) return;
  if (charging_notice_enabled_) show_power_notice(PowerNotice::Charging);
  if (charging_sound_) play_tones(kChargingTones, sizeof(kChargingTones) / sizeof(kChargingTones[0]));
}

void App::reset_charge() {
  charge_seen_ = charged_done_ = below_full_seen_ = false;
  charge_stopped_reads_ = 0;
}

void App::dismiss_charging_notice(bool darken) {
  if (power_notice_ == PowerNotice::None) return;
  power_notice_ = PowerNotice::None;
  if (ui_) ui_->invalidate();
  update_model();
  if (darken && charging_notice_darkens_) {
    display_sleeping_ = true;
    apply_backlight();
  }
  charging_notice_darkens_ = false;
}

void App::dismiss_battery_alert() {
  if (!battery_alert_) return;
  battery_alert_ = 0;
  if (ui_) ui_->invalidate();
  update_model();
}

void App::power_tick() {
  if (hal_.power && (!power_read_at_ || now() - power_read_at_ >= 5000)) {
    power_status_ = hal_.power->read();
    power_read_at_ = now();
    sensors_dirty_ = true;
    if (settings_open()) update_model();
    battery_alert_check();
    if (power_status_) {
      note_supply(power_status_->external_power);
      charged_check();
    }
  }
  if (power_notice_ != PowerNotice::None &&
      (static_cast<int32_t>(now() - charging_notice_until_) >= 0 || mode_ != Mode::Idle || prompt_showing() ||
       (overlay_ != Overlay::None && !menu_open()) || battery_alert_ || alarm_ || face_down_ || settings_open() ||
       !wifi_setup_text_.empty() || phone_pairing_ || ota_busy() || ota_ == Ota::Restarting || plugged_ != true))
    dismiss_charging_notice(static_cast<int32_t>(now() - charging_notice_until_) >= 0);
  if (battery_alert_ && (static_cast<int32_t>(now() - battery_alert_until_) >= 0 || mode_ != Mode::Idle ||
                         prompt_showing() || alarm_ || face_down_ || settings_open() || !wifi_setup_text_.empty() ||
                         phone_pairing_ || ota_busy() || ota_ == Ota::Restarting))
    dismiss_battery_alert();
  constexpr uint32_t kPowerKeyPollMs = 100;
    if (hal_.power && now() - power_key_polled_at_ >= kPowerKeyPollMs) {
    power_key_polled_at_ = now();
    if (hal_.power->take_key_press()) on_power_key();
    if (display_sleeping_) {
      const auto external = hal_.power->external_power();
      on_battery_ = external.has_value() && !*external;
      if (external.has_value()) note_supply(external);
    }
  }
  bool doze = false;
  if (hal_.display && hal_.display->info().has_backlight && (screen_timeout_ms_ || display_sleeping_)) {
    const bool busy = screen_busy();
    const bool settled = phase_ == Phase::NoNetwork || (phase_ == Phase::Online && paired_);
    const bool ringing = alarm_ringing_;
    const bool idle = !busy && !ringing && settled;
    if (busy || (!settled && !display_sleeping_)) {
      wake_display();
    } else if (ringing) {
      if (display_sleeping_ || display_dimmed_) wake_display();
    } else if (idle && screen_timeout_ms_) {
      const uint32_t elapsed = now() - activity_at_;
      if (elapsed >= screen_timeout_ms_ && !display_sleeping_) {
        display_sleeping_ = true;
        apply_backlight();
        if (menu_open()) {
          dismiss_overlay();
          update_model();
        }
      } else if (elapsed >= screen_timeout_ms_ / 2 && !display_dimmed_ && !display_sleeping_) {
        display_dimmed_ = true;
        apply_backlight();
      }
    }
    doze = idle && display_sleeping_ && on_battery_;
  }
  set_dozing(doze);
}

bool App::can_sleep_face_down() const {
  return profile_.motion_sensor && hal_.display && hal_.display->info().has_backlight;
}

bool App::face_down_sleep_enabled() const { return can_sleep_face_down() && face_down_sleep_; }

void App::on_motion(int16_t x_mg, int16_t y_mg, int16_t z_mg) {
  if (s_has_prev_motion && !face_down_ && !display_sleeping_) {
    const int delta_x = std::abs(static_cast<int>(x_mg) - static_cast<int>(s_prev_x));
    const int delta_y = std::abs(static_cast<int>(y_mg) - static_cast<int>(s_prev_y));
    const uint32_t t = now();
    if ((delta_x + delta_y) > 1150 && (t - s_last_flick_ms) > 900) {
      s_last_flick_ms = t;
      activity_at_ = t;
      clock_rest_at_ = t;
      if (!screen_busy() && !settings_open()) {
        clock_showing_ = !clock_showing_;
        apply_backlight();
        if (ui_) ui_->invalidate();
        update_model();
      }
    }
  }
  s_prev_x = x_mg;
  s_prev_y = y_mg;
  s_prev_z = z_mg;
  s_has_prev_motion = true;

  motion_[0] = x_mg;
  motion_[1] = y_mg;
  motion_[2] = z_mg;
  motion_at_ = now();
  motion_seen_ = true;
}

void App::motion_tick() {
  if (!motion_seen_) return;
  const uint32_t t = now() | 1u;
  if (now() - motion_at_ > kMotionStaleMs) {
    down_since_ = up_since_ = 0;
    if (face_down_) leave_face_down();
    return;
  }
  const int x = motion_[0], y = motion_[1], z = motion_[2];
  const bool down = z < kDownZ && std::abs(x) < kDownTiltMg && std::abs(y) < kDownTiltMg;
  const bool up = z > kUpZ;
  down_since_ = down ? (down_since_ ? down_since_ : t) : 0;
  up_since_ = up ? (up_since_ ? up_since_ : t) : 0;
  if (face_down_) {
    if (!face_down_sleep_enabled() || (up_since_ && t - up_since_ >= kFaceUpMs)) leave_face_down();
  } else if (face_down_sleep_enabled() && down_since_ && t - down_since_ >= kFaceDownMs) {
    enter_face_down();
  }
}

void App::enter_face_down() {
  face_down_ = true;
  reply_while_face_down_ = mode_ == Mode::Responding;
  if (mode_ == Mode::Listening) cancel_listening("face down");
  alarm_ringing_ = false;
  stop_playback();
  if (settings_open()) close_settings();
  display_dimmed_ = false;
  display_sleeping_ = true;
  clock_showing_ = false;
  apply_backlight();
  log(LogLevel::Info, "face down: screen off, Hermes muted");
  update_model();
}

void App::leave_face_down() {
  face_down_ = false;
  down_since_ = 0;
  if (reply_while_face_down_ && !reply_.empty()) {
    reply_until_ = now() + kReplyLingerMs;
    scroll_ = 0;
    page_at_ = now() + page_dwell_ms();
  }
  reply_while_face_down_ = false;
  wake_display();
  log(LogLevel::Info, "face up: screen on");
}

bool App::clock_blocked() const {
  if (!hal_.display) return true;
  if (phase_ == Phase::Boot) return true;
  if (screen_busy() || settings_open() || (overlay_ != Overlay::None && overlay_ != Overlay::Widgets)) return true;
  if (alarm_ || timer_active()) return true;
  if (!fatal_.empty() || !notice_.empty()) return true;
  if (power_status_ && power_status_->battery_percent && *power_status_->battery_percent <= 10 &&
      power_status_->external_power == false)
    return true;
  if (!reply_.empty() && static_cast<int32_t>(reply_until_ - now()) > 0) return true;
  if (!hint_flash_.empty()) return true;
  if (display_sleeping_) return true;
  return false;
}

void App::clock_tick() {
  if (clock_blocked()) {
    clock_rest_at_ = now();
    if (clock_showing_) {
      clock_showing_ = false;
      apply_backlight();
      update_model();
    }
    return;
  }
  if (clock_showing_) return;

  if (!s_home_clock_booted) {
    s_home_clock_booted = true;
    clock_showing_ = true;
    apply_backlight();
    update_model();
    return;
  }

  const uint32_t return_ms = clock_after_ms_ > 0 ? clock_after_ms_ : 8000;
  const uint32_t rest_at = static_cast<int32_t>(clock_rest_at_ - activity_at_) >= 0 ? clock_rest_at_ : activity_at_;

if (static_cast<int32_t>(now() - rest_at) < static_cast<int32_t>(return_ms)) return;
clock_showing_ = true;
apply_backlight();
update_model();
}
json::Value App::power_value() const {
json::Value value = json::Value::object();
value.set("available", power_status_.has_value());
if (!power_status_) return value;
const auto& p = *power_status_;
if (p.battery_present) value.set("battery_present", *p.battery_present);
if (p.battery_mv) value.set("battery_mv", *p.battery_mv);
if (p.battery_percent) value.set("battery_percent", *p.battery_percent);
if (p.charging) value.set("charging", *p.charging);
if (p.external_power) value.set("external_power", *p.external_power);
return value;
}
}  // namespace hg
