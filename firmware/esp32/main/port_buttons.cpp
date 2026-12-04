// Active-low push buttons, and a resistor ladder of keys on one ADC pin, both
// polled from the app task with a short debounce.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include "driver/gpio.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace hgp {
namespace {
constexpr const char* TAG = "hg.buttons";
constexpr uint8_t kDebounceTicks = 3;  // 3 polls at ~10 ms
// Ladder timing, from FoloToy's ai-passport BSP (BSP_BTN_CONFIRM_MS 40,
// BSP_BTN_HOLD_MS 120): a key's contact bounces through the windows above its
// own on the way down, so a reading must hold before it is believed.
constexpr int64_t kLadderConfirmUs = 40 * 1000;  // no key -> a key
constexpr int64_t kLadderHoldUs = 120 * 1000;    // a key -> another window
// 12 dB attenuation's nominal full scale, for boards whose ADC has no
// calibration scheme (the curve-fitting one is used when it does).
constexpr int kAdcFullScaleMv = 3100;

hg::Button role_to_button(ButtonRole role) {
  switch (role) {
    case ButtonRole::Talk: return hg::Button::Talk;
    case ButtonRole::Cancel: return hg::Button::Cancel;
    case ButtonRole::Up: return hg::Button::Up;
    case ButtonRole::Down: return hg::Button::Down;
  }
  return hg::Button::Talk;
}
}  // namespace

void Buttons::begin(const ButtonConfig& cfg, const AdcButtonConfig& ladder) {
  const int gpios[4] = {cfg.talk, cfg.cancel, cfg.up, cfg.down};
  const hg::Button ids[4] = {hg::Button::Talk, hg::Button::Cancel, hg::Button::Up, hg::Button::Down};
  for (int i = 0; i < 4; ++i) {
    buttons_[i].gpio = gpios[i];
    buttons_[i].id = ids[i];
    if (gpios[i] < 0) continue;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << gpios[i];
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);
  }

  ladder_cfg_ = ladder;
  if (!ladder.enabled || ladder.gpio < 0 || ladder.count == 0) return;
  // The pin keeps the board's own pull-up: an ESP32's internal one is about
  // 45 k and would compress every window into the first few millivolts.
  adc_unit_t unit;
  if (adc_oneshot_io_to_channel(ladder.gpio, &unit, &ladder_channel_) != ESP_OK) {
    ESP_LOGE(TAG, "GPIO%d is not an ADC pin; keys on the ladder stay dead", ladder.gpio);
    return;
  }
  adc_oneshot_unit_init_cfg_t init = {};
  init.unit_id = unit;
  if (adc_oneshot_new_unit(&init, &ladder_) != ESP_OK) {
    ladder_ = nullptr;
    ESP_LOGE(TAG, "could not open ADC unit %d for the key ladder", static_cast<int>(unit));
    return;
  }
  adc_oneshot_chan_cfg_t channel = {};
  channel.atten = ADC_ATTEN_DB_12;
  channel.bitwidth = ADC_BITWIDTH_DEFAULT;
  if (adc_oneshot_config_channel(ladder_, ladder_channel_, &channel) != ESP_OK) {
    adc_oneshot_del_unit(ladder_);
    ladder_ = nullptr;
    ESP_LOGE(TAG, "could not configure the ladder's ADC channel");
    return;
  }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  adc_cali_curve_fitting_config_t calibration = {};
  calibration.unit_id = unit;
  calibration.chan = ladder_channel_;
  calibration.atten = channel.atten;
  calibration.bitwidth = channel.bitwidth;
  if (adc_cali_create_scheme_curve_fitting(&calibration, &ladder_calibration_) != ESP_OK) {
    ladder_calibration_ = nullptr;
  }
#endif
  // The first conversions after the channel is configured read high; drop a few
  // so the first poll does not report a key.
  for (int i = 0; i < 8; ++i) {
    int raw;
    adc_oneshot_read(ladder_, ladder_channel_, &raw);
  }
  ESP_LOGI(TAG, "%u keys on GPIO%d, calibrated voltage %s", static_cast<unsigned>(ladder.count), ladder.gpio,
           ladder_calibration_ ? "available" : "unavailable");
}

void Buttons::poll(hg::App& app) {
  poll_gpio(app);
  if (ladder_) poll_ladder(app);
}

void Buttons::poll_gpio(hg::App& app) {
  for (auto& b : buttons_) {
    if (b.gpio < 0) continue;
    bool down = gpio_get_level(static_cast<gpio_num_t>(b.gpio)) == 0;
    if (down == b.pressed) {
      b.stable = 0;
      continue;
    }
    if (++b.stable >= kDebounceTicks) {
      b.pressed = down;
      b.stable = 0;
      app.on_button(b.id, down);
    }
  }
}

int Buttons::ladder_window(int mv) const {
  for (int i = 0; i < ladder_cfg_.count && i < 4; ++i) {
    if (mv >= ladder_cfg_.windows[i].min_mv && mv < ladder_cfg_.windows[i].max_mv) return i;
  }
  return -1;  // released: above every window
}

void Buttons::poll_ladder(hg::App& app) {
  int raw = 0;
  if (adc_oneshot_read(ladder_, ladder_channel_, &raw) != ESP_OK) return;
  int mv = raw * kAdcFullScaleMv / 4095;
  if (ladder_calibration_ && adc_cali_raw_to_voltage(ladder_calibration_, raw, &mv) != ESP_OK) return;
  const int window = ladder_window(mv);
  const int64_t now = esp_timer_get_time();

  if (window == key_) {
    // Back on the confirmed key. A reading that left and returned here is no
    // longer a candidate: it has to hold again before it can replace the key, so
    // two separate bounces cannot add up to one release. The hold clocks below
    // stay on `key_since_us_`, which only a confirmed change moves.
    pending_ = key_;
    pending_since_us_ = now;
    if (key_ < 0 || cancelled_) return;
    if (static_cast<int>(ladder_cfg_.cancel_long_press) != key_) return;
    if (now - key_since_us_ < static_cast<int64_t>(ladder_cfg_.cancel_long_press_ms) * 1000) return;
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
    app.on_button(role_to_button(ladder_cfg_.windows[key_].role), false);
    cancelled_ = true;
    return;
  }

  // A different window: it must hold before it is believed.
  if (window != pending_) {
    pending_ = window;
    pending_since_us_ = now;
  }
  const int64_t needed_us = key_ < 0 ? kLadderConfirmUs : kLadderHoldUs;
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
        app.on_button(role_to_button(ladder_cfg_.windows[key_].role), true);
      }
    }
    // A long press already replaced the key with a CANCEL that was pressed and
    // released then; nothing is left to lift.
    if (!cancelled_) app.on_button(role_to_button(ladder_cfg_.windows[key_].role), false);
    cancelled_ = false;
  }
  key_ = window;
  key_since_us_ = now;
  pending_ = window;
  pending_since_us_ = now;
  if (key_ >= 0) {
    const bool ok_key = static_cast<int>(ladder_cfg_.cancel_long_press) == key_;
    const bool irrev = app.talk_press_irreversible();
    if (ok_key && irrev) {
      // Holding this key voids the press, and reporting it now would send the
      // recording or answer the question the hold means to leave alone: wait for
      // the release or the hold to decide, and keep the silence detector from
      // ending the utterance (or giving up on it) in the meantime.
      deferred_press_ = true;
      app.hold_end_of_speech(true);
    } else {
      app.on_button(role_to_button(ladder_cfg_.windows[key_].role), true);
    }
  }
}

}  // namespace hgp
