#include "port_bmgr.hpp"

#include <algorithm>
#include <cstring>

#include "port_bmgr_custom.hpp"
#include "esp_timer.h"
#if CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT
#include "dev_button.h"
#include "iot_button.h"
#endif
#if HG_HAS_CUSTOM_ADC_BUTTONS
#include "esp_adc/adc_cali_scheme.h"
#include "periph_adc.h"
#endif
#if HG_HAS_CUSTOM_ROTARY_ENCODER
#include "periph_gpio.h"
#endif

namespace hgp {
namespace {

constexpr hg::Button kRoles[] = {hg::Button::Talk, hg::Button::Cancel, hg::Button::Up, hg::Button::Down, hg::Button::Cancel};

void power_key(hg::App& app, bool pressed, bool cancel) {
  if (cancel) app.on_button(hg::Button::Cancel, pressed);
  else if (pressed) app.wake_display();
}

}  // namespace

void BmgrButtons::begin(bool power_key_owned) {
#if CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT
  static constexpr const char* kNames[] = {"btn_talk", "btn_cancel", "btn_up", "btn_down", "btn_pwr"};
  for (size_t i = 0; i < std::size(kNames); ++i) {
#if !CONFIG_HG_TALK_KEY
    if (i == 0) continue;
#endif
    if (i == 4 && power_key_owned) continue;  // the latch handles the long press
    const char* name = kNames[i];
    if (i == 1 && !bmgr_has_device(name, "button")) name = "button_key2";
    bool use_board_key = i == 0;
#if CONFIG_HG_WAKE_KEY && !CONFIG_HG_TALK_KEY
    use_board_key = i == 4;
#endif
    if (use_board_key && !bmgr_has_device(name, "button")) {
      for (const char* fallback : {"button_key1", "boot_button", "ai_button", "function1_button"}) {
        if (bmgr_has_device(fallback, "button")) {
          name = fallback;
          break;
        }
      }
    }
    if (!bmgr_has_device(name, "button")) continue;
    const auto* dev = static_cast<const dev_button_handles_t*>(bmgr_device(name));
    if (dev && dev->num_buttons) buttons_[i].handle = dev->button_handles[0];
  }
#else
  (void)power_key_owned;
#endif
#if HG_HAS_CUSTOM_ADC_BUTTONS
  begin_ladder();
#endif
#if HG_HAS_CUSTOM_EXPANDER_KEY
  if (const auto* key = bmgr_config<dev_custom_expander_key_config_t>("expander_key")) {
    expander_pin_ = key->pin;
    expander_active_low_ = key->active_low;
    expander_talk_ = std::strcmp(key->role, "talk") == 0;
  }
#endif
#if HG_HAS_CUSTOM_EXPANDER_CTRL
  if (expander_pin_ < 0 && !buttons_[1].handle) {
    if (const auto* ctrl = bmgr_config<dev_custom_expander_ctrl_config_t>("expander_ctrl");
        ctrl && ctrl->key_bit >= 0) {
      expander_pin_ = ctrl->key_bit;
      expander_active_low_ = !ctrl->key_active_high;
    }
  }
#endif
#if HG_HAS_CUSTOM_ROTARY_ENCODER
  begin_encoder();
#endif
}

bool BmgrButtons::has_talk() const {
#if HG_HAS_CUSTOM_ADC_BUTTONS
  if (ladder_) return true;
#endif
#if HG_HAS_CUSTOM_EXPANDER_KEY || HG_HAS_CUSTOM_EXPANDER_CTRL
  if (expander_pin_ >= 0 && expander_talk_) return true;
#endif
  return buttons_[0].handle != nullptr;
}

bool BmgrButtons::has_wake_key() const {
#if HG_HAS_CUSTOM_EXPANDER_KEY || HG_HAS_CUSTOM_EXPANDER_CTRL
  if (expander_pin_ >= 0) return true;
#endif
  return has_talk() || buttons_[4].handle;
}

bool BmgrButtons::has_cancel() const {
#if HG_HAS_CUSTOM_ADC_BUTTONS
  if (ladder_) return true;
#endif
#if HG_HAS_CUSTOM_EXPANDER_KEY || HG_HAS_CUSTOM_EXPANDER_CTRL
  if (expander_pin_ >= 0 && !expander_talk_) return true;
#endif
  return buttons_[1].handle || buttons_[4].handle;
}

bool BmgrButtons::has_scroll() const {
#if HG_HAS_CUSTOM_ADC_BUTTONS
  if (ladder_) return true;
#endif
#if HG_HAS_CUSTOM_ROTARY_ENCODER
  if (encoder_ || a_ != GPIO_NUM_NC) return true;
#endif
  return buttons_[2].handle && buttons_[3].handle;
}

void BmgrButtons::poll(hg::App& app, bool cancel_with_power_key) {
#if CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT
  for (size_t i = 0; i < std::size(buttons_); ++i) {
    auto& button = buttons_[i];
    if (!button.handle) continue;
    const bool down = iot_button_get_key_level(static_cast<button_handle_t>(button.handle)) != 0;
    if (down == button.pressed) button.stable = 0;
    else if (++button.stable >= 3) {
      button.stable = 0;
      button.pressed = down;
      if (i == 4) power_key(app, down, cancel_with_power_key);
      else app.on_button(kRoles[i], down);
    }
  }
#endif
#if HG_HAS_CUSTOM_EXPANDER_KEY || HG_HAS_CUSTOM_EXPANDER_CTRL
  bool high = false;
  if (expander_pin_ >= 0 && bmgr_expander_read(expander_pin_, high)) {
    const bool down = high != expander_active_low_;
    if (!expander_seen_) {
      expander_seen_ = true;
      expander_boot_hold_ = expander_pressed_ = down;
    } else if (down != expander_pressed_) {
      expander_pressed_ = down;
      if (expander_boot_hold_) expander_boot_hold_ = false;
      else if (expander_talk_) app.on_button(hg::Button::Talk, down);
      else power_key(app, down, cancel_with_power_key);
    }
  }
#endif
#if HG_HAS_CUSTOM_ROTARY_ENCODER
  int detents = take_detents();
  while (detents) {
    const auto button = detents > 0 ? hg::Button::Up : hg::Button::Down;
    detents += detents > 0 ? -1 : 1;
    app.on_button(button, true);
    app.on_button(button, false);
  }
#endif
#if HG_HAS_CUSTOM_ADC_BUTTONS
  if (ladder_) poll_ladder(app);
#endif
  (void)app;
  (void)cancel_with_power_key;
}

#if HG_HAS_CUSTOM_ADC_BUTTONS
namespace {
constexpr hg::Button kLadderRoles[] = {hg::Button::Up, hg::Button::Down, hg::Button::Talk};
}

void BmgrButtons::begin_ladder() {
  ladder_cfg_ = bmgr_config<dev_custom_adc_buttons_config_t>("adc_buttons");
  if (!ladder_cfg_) return;
  const auto* cfg = bmgr_periph_config<periph_adc_config_t>(ladder_cfg_->peripheral_name);
  const auto* adc = cfg ? bmgr_periph<periph_adc_handle_t>(ladder_cfg_->peripheral_name) : nullptr;
  if (!adc) return;
  const auto& one = cfg->cfg.oneshot;
  ladder_ = adc->oneshot;
  ladder_channel_ = one.channel_id;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  adc_cali_curve_fitting_config_t cal{};
  cal.unit_id = one.unit_cfg.unit_id;
  cal.chan = one.channel_id;
  cal.atten = one.chan_cfg.atten;
  cal.bitwidth = one.chan_cfg.bitwidth;
  if (adc_cali_create_scheme_curve_fitting(&cal, &ladder_calibration_) != ESP_OK) ladder_calibration_ = nullptr;
#endif
  // Ignore the ADC's startup conversions before checking the key windows.
  for (int i = 0; i < 8; ++i) {
    int raw;
    adc_oneshot_read(ladder_, ladder_channel_, &raw);
  }
}

void BmgrButtons::poll_ladder(hg::App& app) {
  int raw = 0;
  if (adc_oneshot_read(ladder_, ladder_channel_, &raw) != ESP_OK) return;
  int mv = raw * ladder_cfg_->adc_full_scale_mv / 4095;
  if (ladder_calibration_ && adc_cali_raw_to_voltage(ladder_calibration_, raw, &mv) != ESP_OK) return;
  const auto& cfg = *ladder_cfg_;
  int window = -1;
  if (mv >= cfg.up_min_mv && mv < cfg.up_max_mv) window = 0;
  else if (mv >= cfg.down_min_mv && mv < cfg.down_max_mv) window = 1;
  else if (mv >= cfg.talk_min_mv && mv < cfg.talk_max_mv) window = 2;
  constexpr int kTalkWindow = 2;
  const int64_t now = esp_timer_get_time();

  if (window == key_) {
    // Back on the confirmed key. A reading that left and returned here is no
    // longer a candidate: it has to hold again before it can replace the key, so
    // two separate bounces cannot add up to one release. The hold clocks below
    // stay on `key_since_us_`, which only a confirmed change moves.
    pending_ = key_;
    pending_since_us_ = now;
    if (key_ < 0 || cancelled_) return;
    if (kTalkWindow != key_) return;
    if (now - key_since_us_ < static_cast<int64_t>(cfg.cancel_long_press_ms) * 1000) return;
    // A board with no Cancel key holds its OK key instead: the hold is the CANCEL the
    // screen names, sent the way the touch boards send theirs — a whole CANCEL tap while
    // the key is still held. For a press that was reported, the key's release follows;
    // letting go of the key first would send the recording instead of dropping it. A press
    // that was withheld has no release to send: the CANCEL tap alone discards the tap-mode
    // recording it would have sent, or answers "no" to the question it would have answered.
    if (deferred_press_) {
      deferred_press_ = false;
      app.hold_end_of_speech(false);
      const uint32_t held_ms = static_cast<uint32_t>((now - key_since_us_) / 1000);
      // Only while the act the press was withheld for is still there. A recording that
      // ended on its own limit or a question that expired while the key was down leaves
      // nothing to cancel, and a CANCEL now would land on whatever came next. A key that
      // went down before the question was armed was not meant for it either.
      if (app.talk_press_irreversible() && app.question_takes_press(held_ms)) {
        app.on_button(hg::Button::Cancel, true);
        app.on_button(hg::Button::Cancel, false);
      }
      cancelled_ = true;
      return;
    }
    app.on_button(hg::Button::Cancel, true);
    app.on_button(hg::Button::Cancel, false);
    app.on_button(kLadderRoles[key_], false);
    cancelled_ = true;
    return;
  }

  // A different window: it must hold before it is believed.
  if (window != pending_) {
    pending_ = window;
    pending_since_us_ = now;
  }
  const int64_t needed_us = (key_ < 0 ? cfg.confirm_press_ms : cfg.switch_window_ms) * 1000;
  if (now - pending_since_us_ < needed_us) return;
  // The reading held long enough: the key changes.
  if (key_ >= 0) {
    // A tap-mode recording is still open and this key's press was withheld: the
    // release is what sends it, so report the press first.
    if (deferred_press_) {
      deferred_press_ = false;
      app.hold_end_of_speech(false);
      // Still the same irrecoverable act? Then this release carries it out: the
      // recording is sent, or the question answered. Otherwise the recording ended
      // on its own limit or the question expired while the key was held, and
      // replaying the press would start a new recording instead. The question is
      // asked with the key's age: on_button() would judge the replay by this moment,
      // and a key that went down before the question was armed must not answer it.
      const uint32_t held_ms = static_cast<uint32_t>((now - key_since_us_) / 1000);
      if (app.talk_press_irreversible() && app.question_takes_press(held_ms)) {
        app.on_button(kLadderRoles[key_], true);
      }
    }
    // A long press already replaced the key with a CANCEL that was pressed and
    // released then; nothing is left to lift.
    if (!cancelled_) app.on_button(kLadderRoles[key_], false);
    cancelled_ = false;
  }
  key_ = window;
  key_since_us_ = now;
  pending_ = window;
  pending_since_us_ = now;
  if (key_ >= 0) {
    const bool ok_key = kTalkWindow == key_;
    const bool irrev = app.talk_press_irreversible();
    if (ok_key && irrev) {
      // Holding this key voids the press, and reporting it now would send the
      // recording or answer the question the hold means to leave alone: wait for
      // the release or the hold to decide, and keep the silence detector from
      // ending the utterance (or giving up on it) in the meantime.
      deferred_press_ = true;
      app.hold_end_of_speech(true);
    } else {
      app.on_button(kLadderRoles[key_], true);
    }
  }
}

#endif

#if HG_HAS_CUSTOM_ROTARY_ENCODER
void BmgrButtons::begin_encoder() {
  const auto* cfg = bmgr_config<dev_custom_rotary_encoder_config_t>("rotary_encoder");
  if (!cfg) return;
  take_encoder_ = bmgr_extra<int (*)(void*)>("rotary_encoder_take");
  if (take_encoder_) {
    encoder_ = bmgr_device("rotary_encoder");
    return;
  }

  const auto* a = bmgr_periph<periph_gpio_handle_t>(cfg->peripheral_names[0]);
  const auto* b = bmgr_periph<periph_gpio_handle_t>(cfg->peripheral_names[1]);
  if (!a || !b || !gpio_isr_service()) return;
  a_ = a->gpio_num;
  b_ = b->gpio_num;
  pulse_per_detent_ = cfg->pulse_per_detent;
  steps_per_detent_ = std::max<int>(1, cfg->steps_per_detent);
  state_ = (gpio_get_level(a_) << 1) | gpio_get_level(b_);
  const auto edge = pulse_per_detent_ ? GPIO_INTR_NEGEDGE : GPIO_INTR_ANYEDGE;
  gpio_set_intr_type(a_, edge);
  gpio_set_intr_type(b_, edge);
  if (gpio_isr_handler_add(a_, &encoder_edge, this) != ESP_OK) return;
  if (gpio_isr_handler_add(b_, pulse_per_detent_ ? &encoder_b_edge : &encoder_edge, this) != ESP_OK)
    gpio_isr_handler_remove(a_);
}

void BmgrButtons::encoder_edge(void* arg) {
  auto* self = static_cast<BmgrButtons*>(arg);
  if (self->pulse_per_detent_) {
    self->pulse(1);
    return;
  }
  static constexpr int8_t kStep[] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
  portENTER_CRITICAL_ISR(&self->encoder_lock_);
  const uint8_t next = (gpio_get_level(self->a_) << 1) | gpio_get_level(self->b_);
  self->steps_ += kStep[(self->state_ << 2) | next];
  self->state_ = next;
  if (std::abs(self->steps_) >= self->steps_per_detent_) {
    self->detents_ += self->steps_ > 0 ? 1 : -1;
    self->steps_ = 0;
  }
  portEXIT_CRITICAL_ISR(&self->encoder_lock_);
}

void BmgrButtons::encoder_b_edge(void* arg) {
  static_cast<BmgrButtons*>(arg)->pulse(-1);
}

void BmgrButtons::pulse(int channel) {
  // The first falling edge gives the direction. Its partner (or a timeout)
  // completes the detent; a quadrature decoder would cancel these two pulses.
  const int64_t now = esp_timer_get_time();
  portENTER_CRITICAL_ISR(&encoder_lock_);
  if (last_edge_us_ == INT64_MIN || now - last_edge_us_ >= 20000) {
    last_edge_us_ = now;
    if (!first_) first_ = channel;
    else if (channel != first_) {
      detents_ -= first_;
      first_ = 0;
    }
  }
  portEXIT_CRITICAL_ISR(&encoder_lock_);
}

int BmgrButtons::take_detents() {
  if (encoder_) return take_encoder_(encoder_);
  const int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&encoder_lock_);
  if (first_ && now - last_edge_us_ >= 200000) {
    detents_ -= first_;
    first_ = 0;
  }
  const int count = std::exchange(detents_, 0);
  portEXIT_CRITICAL(&encoder_lock_);
  return count;
}
#endif

}  // namespace hgp
