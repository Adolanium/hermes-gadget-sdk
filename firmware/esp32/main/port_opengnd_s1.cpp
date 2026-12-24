// OpenGND S1 (SKU-01) early soft-power latch and battery safety supervisor.
// Compiled only when CONFIG_HG_BOARD_OPENGND_S1 is enabled.
// Adapted from components/opengnd_board_power in OpenGND/s1-firmware (Apache-2.0,
// Copyright 2026 OpenGND Contributors) at commit a9048f3130e4983c10187c7548e28ca31036255a;
// see NOTICE.
//
// Hardware safety gates (Power Standard v1.2.0):
//   1. Early boot latch on GPIO7 (RTC_GPIO7) with rtc_gpio_hold_en() before app_main.
//   2. High-priority supervisor task (`ognd_pwr_sup`) with 150 ms key-release gate.
//   3. 2-stage silicon RTC WDT (15 s RESET_SYSTEM -> +5 s RESET_RTC).
//   4. Physical hard power-off chords (SW4 >= 4 s or SW4+SW3 >= 2 s) releasing GPIO7 hold.
//   5. Low-battery UVLO protection (3 consecutive readings < 3250 mV when on battery).
#include "sdkconfig.h"
#if CONFIG_HG_BOARD_OPENGND_S1

#include <atomic>
#include <cstdint>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_private/startup_internal.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "port.hpp"
#include "soc/rtc.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/rtc_cntl_struct.h"
#ifndef RTC_CNTL_WDT_WKEY_VALUE
#define RTC_CNTL_WDT_WKEY_VALUE 0x50D83AA1U
#endif
#if defined(__has_include) && __has_include("hal/wdt_hal.h")
#include "hal/wdt_hal.h"
#define OGND_S1_HAS_WDT_HAL 1
#else
#define OGND_S1_HAS_WDT_HAL 0
#endif

namespace {

hgp::LatchPower* s_latch_power = nullptr;

constexpr const char* TAG = "ognd_s1_pwr";
constexpr gpio_num_t kPwrHoldGpio = GPIO_NUM_7;
constexpr gpio_num_t kSw4Gpio = GPIO_NUM_18;
constexpr gpio_num_t kSw3Gpio = GPIO_NUM_48;
constexpr gpio_num_t kChrgGpio = GPIO_NUM_6;
constexpr int64_t kReleaseGateMs = 150;
constexpr int64_t kOffSw4Ms = 4000;
constexpr int64_t kOffChordMs = 2000;
constexpr uint16_t kUvloMv = 3250;
constexpr int kUvloStreak = 3;
constexpr uint32_t kRwdtStage0Ms = 15000;
constexpr uint32_t kRwdtStage1Ms = 5000;

#if OGND_S1_HAS_WDT_HAL
wdt_hal_context_t s_rwdt;
#endif
bool s_rwdt_armed = false;
// The app task (Settings, an SW4 hold) cuts the latch while the supervisor feeds. A feed inside
// rwdt_disable() would write-protect the registers again and leave an unfed watchdog running.
portMUX_TYPE s_rwdt_lock = portMUX_INITIALIZER_UNLOCKED;

void rwdt_arm() {
  const uint32_t slow_hz = rtc_clk_slow_freq_get_hz();
  const uint32_t stg0_ticks = (uint32_t)(((uint64_t)kRwdtStage0Ms * slow_hz) / 1000U);
  const uint32_t stg1_ticks = (uint32_t)(((uint64_t)kRwdtStage1Ms * slow_hz) / 1000U);
  portENTER_CRITICAL(&s_rwdt_lock);
#if OGND_S1_HAS_WDT_HAL
  wdt_hal_init(&s_rwdt, WDT_RWDT, 0, false);
  wdt_hal_write_protect_disable(&s_rwdt);
  wdt_hal_config_stage(&s_rwdt, WDT_STAGE0, stg0_ticks, WDT_STAGE_ACTION_RESET_SYSTEM);
  wdt_hal_config_stage(&s_rwdt, WDT_STAGE1, stg1_ticks, WDT_STAGE_ACTION_RESET_RTC);
  wdt_hal_enable(&s_rwdt);
  wdt_hal_feed(&s_rwdt);
  wdt_hal_write_protect_enable(&s_rwdt);
#else
  RTCCNTL.wdt_wprotect = RTC_CNTL_WDT_WKEY_VALUE;
  RTCCNTL.wdt_config0.en = 0;
  RTCCNTL.wdt_config0.flashboot_mod_en = 0;
  RTCCNTL.wdt_config0.appcpu_reset_en = 1;
  RTCCNTL.wdt_config0.procpu_reset_en = 1;
  RTCCNTL.wdt_config0.pause_in_slp = 1;
  RTCCNTL.wdt_config0.cpu_reset_length = 7;
  RTCCNTL.wdt_config0.sys_reset_length = 7;
  RTCCNTL.wdt_config0.stg0 = 3;  // RESET_SYSTEM
  RTCCNTL.wdt_config1 = stg0_ticks >> 1;
  RTCCNTL.wdt_config0.stg1 = 4;  // RESET_RTC
  RTCCNTL.wdt_config2 = stg1_ticks;
  RTCCNTL.wdt_config0.stg2 = 0;
  RTCCNTL.wdt_config0.stg3 = 0;
  RTCCNTL.wdt_config0.en = 1;
  RTCCNTL.wdt_feed.feed = 1;
  RTCCNTL.wdt_wprotect = 0;
#endif
  s_rwdt_armed = true;
  portEXIT_CRITICAL(&s_rwdt_lock);
}

void rwdt_feed() {
  portENTER_CRITICAL(&s_rwdt_lock);
  if (s_rwdt_armed) {
#if OGND_S1_HAS_WDT_HAL
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_feed(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
#else
    RTCCNTL.wdt_wprotect = RTC_CNTL_WDT_WKEY_VALUE;
    RTCCNTL.wdt_feed.feed = 1;
    RTCCNTL.wdt_wprotect = 0;
#endif
  }
  portEXIT_CRITICAL(&s_rwdt_lock);
}

void rwdt_disable() {
  portENTER_CRITICAL(&s_rwdt_lock);
  if (s_rwdt_armed) {
#if OGND_S1_HAS_WDT_HAL
    wdt_hal_write_protect_disable(&s_rwdt);
    wdt_hal_disable(&s_rwdt);
    wdt_hal_write_protect_enable(&s_rwdt);
#else
    RTCCNTL.wdt_wprotect = RTC_CNTL_WDT_WKEY_VALUE;
    RTCCNTL.wdt_config0.en = 0;
    RTCCNTL.wdt_wprotect = 0;
#endif
    s_rwdt_armed = false;
  }
  portEXIT_CRITICAL(&s_rwdt_lock);
}

// IO7 high, held through resets and sleep: the board stays on from the battery.
void latch_on() {
  rtc_gpio_hold_dis(kPwrHoldGpio);
  rtc_gpio_init(kPwrHoldGpio);
  rtc_gpio_set_direction(kPwrHoldGpio, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level(kPwrHoldGpio, 1);
  rtc_gpio_hold_en(kPwrHoldGpio);
  gpio_deep_sleep_hold_en();
}

// The latch was cut but USB kept the chip running.
std::atomic<bool> s_latch_cut{false};

bool hard_power_off() {
  ESP_LOGW(TAG, "cutting IO7 soft-power latch");
  rwdt_disable();
  rtc_gpio_hold_dis(kPwrHoldGpio);
  gpio_deep_sleep_hold_dis();
  rtc_gpio_deinit(kPwrHoldGpio);
  gpio_set_direction(kPwrHoldGpio, GPIO_MODE_OUTPUT);
  gpio_set_level(kPwrHoldGpio, 0);
  vTaskDelay(pdMS_TO_TICKS(600));
  // If USB power kept the chip running after cutting IO7, re-arm the watchdog
  // so the device is never left unsupervised.
  ESP_LOGI(TAG, "still powered after IO7 release (USB attached); re-arming RWDT");
  rwdt_arm();
  s_latch_cut = true;
  return true;
}

void configure_input_pullup(gpio_num_t pin) {
  gpio_config_t cfg = {};
  cfg.pin_bit_mask = 1ULL << pin;
  cfg.mode = GPIO_MODE_INPUT;
  cfg.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&cfg);
}

void supervisor_task(void*) {
  configure_input_pullup(kSw4Gpio);
  configure_input_pullup(kSw3Gpio);
  configure_input_pullup(kChrgGpio);

  // Install the power-off hook and arm RWDT immediately so startup key holds
  // never bypass watchdog feeding, UVLO checks, or LatchPower::power_off().
  if (s_latch_power) s_latch_power->board_power_off = &hard_power_off;
  rwdt_arm();
  ESP_LOGI(TAG, "ognd_pwr_sup armed (RWDT 15s+5s, UVLO 3x<%umV)", kUvloMv);

  bool chords_armed = false;
  int64_t release_since = -1;
  int64_t sw4_since = -1;
  int64_t chord_since = -1;
  int64_t last_uvlo_ms = 0;
  int uvlo_count = 0;
  bool sw4_up_since_cut = false;

  while (true) {
    rwdt_feed();
    const int64_t now = esp_timer_get_time() / 1000;
    const bool sw4 = (gpio_get_level(kSw4Gpio) == 0);
    const bool sw3 = (gpio_get_level(kSw3Gpio) == 0);

    // A new SW4 press after a cut that USB outlived means the board is in use again: latch it,
    // or unplugging USB would cut the power.
    if (s_latch_cut) {
      if (!sw4) {
        sw4_up_since_cut = true;
      } else if (sw4_up_since_cut) {
        sw4_up_since_cut = false;
        s_latch_cut = false;
        latch_on();
        ESP_LOGI(TAG, "SW4 pressed after a power-off on USB: IO7 latched again");
      }
    }

    // 150 ms clean key-release gate applies only to arming physical chords.
    if (!chords_armed) {
      if (!sw4 && !sw3) {
        if (release_since < 0) release_since = now;
        if (now - release_since >= kReleaseGateMs) chords_armed = true;
      } else {
        release_since = -1;
      }
    } else {
      if (sw4 && sw3) {
        if (chord_since < 0) chord_since = now;
        if (now - chord_since >= kOffChordMs) {
          ESP_LOGW(TAG, "SW4+SW3 >= 2s power-off");
          hard_power_off();
          chord_since = now;
        }
      } else {
        chord_since = -1;
      }

      if (sw4 && !sw3) {
        if (sw4_since < 0) sw4_since = now;
        if (now - sw4_since >= kOffSw4Ms) {
          ESP_LOGW(TAG, "SW4 >= 4s power-off");
          hard_power_off();
          sw4_since = now;
        }
      } else {
        sw4_since = -1;
      }
    }

    // Check UVLO every 2 seconds when running on battery only.
    if (now - last_uvlo_ms >= 2000) {
      last_uvlo_ms = now;
      const bool ext_pwr = (gpio_get_level(kChrgGpio) == 0) || usb_serial_jtag_is_connected();
      if (!ext_pwr && s_latch_power) {
        auto st = s_latch_power->read();
        if (st && st->battery_mv && *st->battery_mv > 1000 && *st->battery_mv < kUvloMv) {
          ++uvlo_count;
          ESP_LOGW(TAG, "low battery %u mV (%d/%d)", *st->battery_mv, uvlo_count, kUvloStreak);
          if (uvlo_count >= kUvloStreak) {
            ESP_LOGE(TAG, "UVLO triggered -> safe power-off");
            hard_power_off();
            uvlo_count = 0;
          }
        } else {
          uvlo_count = 0;
        }
      } else {
        uvlo_count = 0;
      }
    }

    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

}  // namespace

// Engage IO7 battery latch as early as possible during ESP-IDF startup.
ESP_SYSTEM_INIT_FN(opengnd_s1_early_latch, CORE, BIT(0), 120) {
  latch_on();
  return ESP_OK;
}

namespace hgp {

void opengnd_s1_start_supervisor(LatchPower& latch_power) {
  s_latch_power = &latch_power;
  s_latch_power->board_power_off = &hard_power_off;
  xTaskCreatePinnedToCore(&supervisor_task, "ognd_pwr_sup", 3072, nullptr, configMAX_PRIORITIES - 1, nullptr, 0);
}

}  // namespace hgp

#endif  // CONFIG_HG_BOARD_OPENGND_S1
