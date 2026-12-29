#include "board.hpp"

#include "sdkconfig.h"

namespace hgp {
namespace {

// Every image carries "HGBOARD=<board name>" so `hermes gadget update` can refuse
// an image built for another board. The name in the config points into it,
// which also keeps the linker from dropping it.
#if CONFIG_HG_BOARD_ESP32S3_BREADBOARD
#define HG_BOARD_NAME "esp32s3-breadboard"
#elif CONFIG_HG_BOARD_ESP_SPARKBOT
#define HG_BOARD_NAME "esp-sparkbot"
#elif CONFIG_HG_BOARD_AMOLED_175
#define HG_BOARD_NAME "esp32s3-touch-amoled-1.75"
#elif CONFIG_HG_BOARD_AMOLED_175C
#define HG_BOARD_NAME "esp32s3-touch-amoled-1.75c"
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_AMOLED_132
#define HG_BOARD_NAME "waveshare-esp32-s3-touch-amoled-1.32"
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_AMOLED_143C
#define HG_BOARD_NAME "waveshare-esp32-s3-touch-amoled-1.43c"
#elif CONFIG_HG_BOARD_AMOLED_18
#define HG_BOARD_NAME "esp32s3-touch-amoled-1.8"
#elif CONFIG_HG_BOARD_AMOLED_206
#define HG_BOARD_NAME "esp32s3-touch-amoled-2.06"
#elif CONFIG_HG_BOARD_AMOLED_216
#define HG_BOARD_NAME "esp32s3-touch-amoled-2.16"
#elif CONFIG_HG_BOARD_ESP_MOSAICO
#define HG_BOARD_NAME "esp-mosaico"
#elif CONFIG_HG_BOARD_WS_ESP32S31_TOUCH_LCD_43C
#define HG_BOARD_NAME "waveshare-esp32-s31-touch-lcd-4.3c"
#elif CONFIG_HG_BOARD_AIPI_LITE
#define HG_BOARD_NAME "aipi-lite"
#elif CONFIG_HG_BOARD_SPOTPEAR_MUMA
#define HG_BOARD_NAME "spotpear-esp32-s3-1.54-muma"
#elif CONFIG_HG_BOARD_SPOTPEAR_BOX128
#define HG_BOARD_NAME "spotpear-esp32-s3-1.28-box"
#elif CONFIG_HG_BOARD_BOX3
#define HG_BOARD_NAME "esp32-s3-box-3"
#elif CONFIG_HG_BOARD_ESP32S3_BOX
#define HG_BOARD_NAME "esp32-s3-box"
#elif CONFIG_HG_BOARD_ESP32S3_KORVO_2
#define HG_BOARD_NAME "esp32-s3-korvo-2"
#elif CONFIG_HG_BOARD_LCDWIKI_ES3C28P
#define HG_BOARD_NAME "lcdwiki-es3c28p"
#elif CONFIG_HG_BOARD_CORES3
#define HG_BOARD_NAME "m5stack-cores3"
#elif CONFIG_HG_BOARD_STICKS3
#define HG_BOARD_NAME "m5stack-sticks3"
#elif CONFIG_HG_BOARD_STOPWATCH
#define HG_BOARD_NAME "m5stack-stopwatch"
#elif CONFIG_HG_BOARD_CARDPUTER_V11
#define HG_BOARD_NAME "cardputer-v11"
#elif CONFIG_HG_BOARD_CARDPUTER_ADV
#define HG_BOARD_NAME "cardputer-adv"
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_185C_V2
#define HG_BOARD_NAME "waveshare-esp32-s3-touch-lcd-1.85c-v2"
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_146
#define HG_BOARD_NAME "esp32-s3-touch-lcd-146"
#elif CONFIG_HG_BOARD_SENSECAP_WATCHER
#define HG_BOARD_NAME "sensecap-watcher"
#elif CONFIG_HG_BOARD_WS_KNOB_LCD_18
#define HG_BOARD_NAME "waveshare-esp32s3-knob-touch-lcd-1.8"
#elif CONFIG_HG_BOARD_ESP_VOCAT
#define HG_BOARD_NAME "esp-vocat"
#elif CONFIG_HG_BOARD_T_DISPLAY_S3
#define HG_BOARD_NAME "tdisplay-s3"
#elif CONFIG_HG_BOARD_CROWPANEL_21
#define HG_BOARD_NAME "crowpanel-2.1"
#elif CONFIG_HG_BOARD_CROWPANEL_50
#define HG_BOARD_NAME "crowpanel-5.0"
#elif CONFIG_HG_BOARD_CROWPANEL_P4_101
#define HG_BOARD_NAME "crowpanel-advance-p4-10.1"
#elif CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_3_4C
#define HG_BOARD_NAME "waveshare-esp32-p4-touch-lcd-3.4c"
#elif CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B
#define HG_BOARD_NAME "waveshare-esp32-p4-wifi6-touch-lcd-7b"
#elif CONFIG_HG_BOARD_WS_P4_86_PANEL
#define HG_BOARD_NAME "waveshare-esp32-p4-86-panel"
#elif CONFIG_HG_BOARD_M5STACK_TAB5
// The rev 1.x and rev 3.x images do not boot on each other's chip: keep their names apart so
// the host never offers one profile's image to the other.
#if CONFIG_ESP32P4_SELECTS_REV_LESS_V3
#define HG_BOARD_NAME "m5stack-tab5"
#else
#define HG_BOARD_NAME "m5stack-tab5-rev3"
#endif
#elif CONFIG_HG_BOARD_WS_ESP32S3_LCD_154
#define HG_BOARD_NAME "waveshare-esp32s3-lcd-154"
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_147
#define HG_BOARD_NAME "esp32-s3-touch-lcd-147"
#elif CONFIG_HG_BOARD_OPENGND_S1
#define HG_BOARD_NAME "opengnd-s1"
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_183
#define HG_BOARD_NAME "waveshare-esp32-s3-touch-lcd-1.83"
#elif CONFIG_HG_BOARD_ESP32_CYD
#define HG_BOARD_NAME "esp32-2432s028-cyd"
#elif CONFIG_HG_BOARD_AI_PASSPORT
#define HG_BOARD_NAME "ai-passport"
#else
#define HG_BOARD_NAME "custom"
#endif
constexpr char kBoardTag[] = "HGBOARD=" HG_BOARD_NAME;
constexpr const char* kBoardName = kBoardTag + 8;

#if CONFIG_HG_BOARD_ESP32S3_BREADBOARD
// Wiring table: docs/hardware.md#esp32-s3-breadboard
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 320;
  b.lcd.height = 240;
  b.lcd.mosi = 11;
  b.lcd.sclk = 12;
  b.lcd.cs = 10;
  b.lcd.dc = 9;
  b.lcd.rst = 8;
  b.lcd.backlight = 7;
  b.mic = {true, 4, 5, 6};
  b.speaker = {true, 15, 16, 17};
  b.buttons = {0, 14, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "B2";
  return b;
}
#elif CONFIG_HG_BOARD_ESP_SPARKBOT
// Hardware facts: techedger/esp_sparkbot dc3b483; see docs/hardware.md#esp-sparkbot.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mosi = 47;
  b.lcd.sclk = 21;
  b.lcd.cs = 44;
  b.lcd.dc = 43;
  b.lcd.backlight = 46;
  b.lcd.spi_mode = 2;  // the BSP's ST7789 panel IO uses SPI mode 2
  b.i2c = {4, 5, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 45;
  b.codec.bclk = 39;
  b.codec.ws = 41;
  b.codec.dout = 42;
  b.codec.din = 40;
  b.codec.mic = MicCodec::Es8311;
  // Factory BSP says no PA control pin. GPIO46 belongs to the LCD backlight.
  b.codec.pa = -1;
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "USB console";
  return b;
}
#elif CONFIG_HG_BOARD_AMOLED_175 || CONFIG_HG_BOARD_AMOLED_175C
// Waveshare ESP32-S3-Touch-AMOLED-1.75: round 466x466 AMOLED (CO5300, QSPI),
// CST9217 touch, ES8311 + ES7210 codecs, AXP2101 PMIC, TCA9554 expander.
// Pins: docs/hardware.md#esp32-s3-touch-amoled-175
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.amoled.enabled = true;
  b.amoled.width = 466;
  b.amoled.height = 466;
  b.amoled.cs = 12;
  b.amoled.sclk = 38;
  b.amoled.d0 = 4;
  b.amoled.d1 = 5;
  b.amoled.d2 = 6;
  b.amoled.d3 = 7;
  b.amoled.rst = 39;
  b.amoled.gap_x = 6;
  b.amoled.round = true;
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 42;
  b.codec.bclk = 9;
  b.codec.ws = 45;
  b.codec.dout = 8;
  b.codec.din = 10;
  b.codec.pa = 46;
  b.touch.enabled = true;
  b.touch.ppi = 266;  // estimate (see TouchConfig::ppi)
  b.touch.addr = 0x5A;
  b.touch.rst = 40;
  b.touch.width = 466;
  b.touch.height = 466;
  b.touch.mirror_x = true;
  b.touch.mirror_y = true;
  // The side PWR key goes to the AXP2101; its conditioned level (SYS_OUT) is on expander
  // pin P4, high while pressed (Waveshare's hardware reference for this board).
  b.pwr_key = {true, 0x20, 4, true};
  b.axp2101 = true;
  b.buttons = {0, -1, -1, -1};  // BOOT also works as TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
#if CONFIG_HG_BOARD_AMOLED_175
  // QMI8658 (0x6B) on the shared bus, behind the display. Measured on a non-C
  // board standing with its USB-C port at the bottom, which puts the picture's
  // right edge up: chip y +1018 mg; lying face down: chip z +968 mg. So device
  // x = +chip y and z = -chip z; device y = +chip x follows from the right-hand
  // rule (no sideways tilt was measured). Face-down sleep reads z and the sizes
  // of x and y only.
  b.imu.enabled = true;
  b.imu.x_from = 1; b.imu.y_from = 0; b.imu.z_from = 2;
  b.imu.x_sign = 1; b.imu.y_sign = 1; b.imu.z_sign = -1;
  b.rtc.enabled = true;  // PCF85063A at 0x51 on the same bus keeps UTC across power loss
  // The microphones hang on ALDO1, which the AXP2101 boots with off. Waveshare's
  // board reference (xiaozhi-esp32's esp32-s3-touch-amoled-1.75 PMIC init; see
  // NOTICE) sets the rail to 3.3 V and enables it ("Enable ALDO1(MIC)") on both
  // the 1.75 and the 1.75C. Not yet checked on a non-C board.
  b.axp_audio_supply = true;
#endif
#if CONFIG_HG_BOARD_AMOLED_175C
  b.amoled.rst = 1;
  b.touch.rst = 2;
  b.codec.mclk = 16;
  b.pwr_key = {};  // This model has no TCA9554: PWR's short press is read from the AXP2101.
  b.axp_power_key = true;
  b.light_sleep = true;
  b.battery_curve = hg::kAmoled175cCurve;
  b.battery_charge_curve = hg::kAmoled175cChargeCurve;
  b.axp_audio_supply = true;  // ALDO1 supplies the analog audio circuit.
  b.codec.speaker_pa = true;  // the amplifier draws power only while sound plays
#endif
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_AMOLED_132
// Waveshare ESP32-S3-Touch-AMOLED-1.32: ESP32-S3-PICO-1-N8R8, round 466x466
// CO5300 over QSPI, CST820 touch, one ES8311 for the speaker and the microphone.
// GPIO 18 held high keeps the battery latch on. No battery sense pin is named
// in the sources used here.
// Pins: docs/hardware.md#waveshare-esp32-s3-touch-amoled-132
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.amoled.enabled = true;
  b.amoled.width = 466;
  b.amoled.height = 466;
  b.amoled.cs = 10;
  b.amoled.sclk = 11;
  b.amoled.d0 = 12;
  b.amoled.d1 = 13;
  b.amoled.d2 = 14;
  b.amoled.d3 = 15;
  b.amoled.rst = 8;
  b.amoled.gap_x = 6;  // esp_lcd_panel_set_gap(panel, 0x06, 0)
  b.amoled.qspi_mhz = 40;
  b.amoled.round = true;
  b.amoled.panel = AmoledPanel::Co5300_132;
  b.i2c = {47, 48, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 38;
  b.codec.bclk = 39;
  b.codec.ws = 41;
  b.codec.dout = 42;
  b.codec.din = 40;
  b.codec.pa = 46;
  b.codec.mic = MicCodec::Es8311;  // the same ES8311 is the microphone
  b.touch.enabled = true;
  b.touch.ppi = 353;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;  // the CST820 sends the same report
  b.touch.addr = 0x15;
  b.touch.rst = 7;  // INT on GPIO 6; the CST816 driver polls
  b.touch.width = 466;
  b.touch.height = 466;
  // GPIO 18 held high keeps the board powered from the battery. A short press
  // on GPIO 17 turns the screen off and on. Holding it releases the latch.
  b.latch_power = {true, -1, 18, -1};
  b.latch_power.key = 17;
  b.buttons = {0, -1, -1, -1};  // BOOT is TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_AMOLED_143C
// Waveshare ESP32-S3-Touch-AMOLED-1.43C: ESP32-S3-PICO-1-N8R8, round 466x466
// CO5300 over QSPI, CST820 touch, ES8311 speaker and ES7210 microphones.
// GPIO 18 enables the codec LDO. It is not a battery latch. GPIO 4 reads the
// cell through a divider of two, and GPIO 7 is low while charging.
// Pins: docs/hardware.md#waveshare-esp32-s3-touch-amoled-143c
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.amoled.enabled = true;
  b.amoled.width = 466;
  b.amoled.height = 466;
  b.amoled.cs = 15;
  b.amoled.sclk = 14;
  b.amoled.d0 = 9;
  b.amoled.d1 = 10;
  b.amoled.d2 = 11;
  b.amoled.d3 = 12;
  b.amoled.rst = 13;
  b.amoled.gap_x = 8;  // esp_lcd_panel_set_gap(panel, 8, 0)
  b.amoled.qspi_mhz = 40;
  b.amoled.round = true;
  b.amoled.panel = AmoledPanel::Co5300_143c;
  b.i2c = {47, 48, 400000};
  // Active-high LDO for the ES8311 and the ES7210, before either codec starts.
  b.power_rails[0] = {18, true};
  b.power_rails_settle_ms = 10;
  b.codec.enabled = true;
  b.codec.mclk = 38;
  b.codec.bclk = 39;
  b.codec.ws = 40;
  b.codec.dout = 41;
  b.codec.din = 42;
  b.codec.pa = 46;
  b.codec.mic = MicCodec::Es7210;
  b.codec.es7210_mics = 0x03;  // MIC1 and MIC2. MIC3 is the playback reference and stays off.
  b.touch.enabled = true;
  b.touch.ppi = 326;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;  // the CST820 sends the same report
  b.touch.addr = 0x15;
  b.touch.rst = 16;  // INT on GPIO 17; the CST816 driver polls
  b.touch.width = 466;
  b.touch.height = 466;
  b.touch.mirror_x = true;  // the panel's MADCTL 0xC0 rotates the picture 180 degrees
  b.touch.mirror_y = true;
  // GPIO 4 is ADC1 channel 3. The example multiplies the calibrated millivolts
  // by two. GPIO 7 is low while the ETA6098 is charging. There is no latch.
  b.latch_power = {true, 4, -1, 7, -1, 2};
  b.latch_power.power_off_supported = false;
  b.latch_power.usb_external_power = true;
  b.buttons = {0, -1, -1, -1};  // BOOT is TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_AMOLED_18
// Waveshare ESP32-S3-Touch-AMOLED-1.8 (V2): rectangular 368x448 AMOLED (CO5300,
// QSPI), CST820 touch, an ES8311 codec with an analog electret microphone,
// AXP2101 PMIC and a TCA9554 expander that drives the display/touch resets.
// Pins: docs/hardware.md#esp32-s3-touch-amoled-18
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.amoled.enabled = true;
  b.amoled.width = 368;
  b.amoled.height = 432;    // the UI stays 8 rows clear of the rounded corners (448 glass - 16)
  b.amoled.cs = 12;
  b.amoled.sclk = 11;
  b.amoled.d0 = 4;
  b.amoled.d1 = 5;
  b.amoled.d2 = 6;
  b.amoled.d3 = 7;
  b.amoled.rst = -1;        // reset comes from the TCA9554 (LCD_RST, P0)
  b.amoled.gap_x = 16;      // the controller RAM is wider than the 368-wide glass
  b.amoled.gap_y = 8;       // the 8-row inset at the top
  b.amoled.corner_inset = 18;  // the top bar's text clears the rounded corners
  b.amoled.panel = AmoledPanel::Co5300_368;
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 16;
  b.codec.bclk = 9;
  b.codec.ws = 45;
  b.codec.dout = 8;
  b.codec.din = 10;
  b.codec.pa = 46;
  b.codec.mic = MicCodec::Es8311;  // analog electret microphone into the ES8311 ADC
  b.touch.enabled = true;
  b.touch.ppi = 322;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;  // the CST820 sends the same report
  b.touch.addr = 0x15;
  b.touch.width = 368;
  b.touch.height = 448;
  b.touch.offset_y = 8;     // touch reports glass rows; the UI starts at row 8
  // The side PWR key goes to the AXP2101; its conditioned level is on expander pin P4,
  // high while pressed, as on the AMOLED-1.75. It acts as CANCEL.
  b.pwr_key = {true, 0x20, 4, true};
  b.axp2101 = true;
  // TCA9554: P0 LCD_RST, P1 the panel's power rail, P2 TOUCH_RST, P4 the PWR key (input).
  b.expander_reset = {0x20, 0x07, 20, 150};
  b.buttons = {0, -1, -1, -1};  // BOOT also works as TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_AMOLED_206
// Waveshare ESP32-S3-Touch-AMOLED-2.06 watch: rectangular 410x502 AMOLED (CO5300,
// QSPI) with rounded corners, FT3168 touch, ES8311 + ES7210 codecs (two
// microphones), NS4150B amplifier, AXP2101 PMIC. No I/O expander.
// Pins: docs/hardware.md#esp32-s3-touch-amoled-206
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.amoled.enabled = true;
  b.amoled.width = 410;
  b.amoled.height = 486;    // the UI stays 8 rows clear of the rounded corners (502 glass - 16)
  b.amoled.cs = 12;
  b.amoled.sclk = 11;
  b.amoled.d0 = 4;
  b.amoled.d1 = 5;
  b.amoled.d2 = 6;
  b.amoled.d3 = 7;
  b.amoled.rst = 8;
  b.amoled.gap_x = 22;      // the controller RAM is wider than the 410-wide glass
  b.amoled.gap_y = 8;       // the 8-row inset at the top
  // The glass corners are ~100 px in radius (measured with a grid): the top bar's text, on glass
  // rows 10-24, needs ~57 px at its top row; 64 plus the bar's 6 px pad leaves some to spare.
  b.amoled.corner_inset = 64;
  b.amoled.panel = AmoledPanel::Co5300_410;
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 16;
  b.codec.bclk = 41;
  b.codec.ws = 45;
  b.codec.dout = 40;
  b.codec.din = 42;
  b.codec.pa = 46;
  b.codec.speaker_pa = true;  // the amplifier draws power only while sound plays
  // Speech measured ~170 RMS on average (peaks ~3.8k) at the default 24 dB: under tap
  // mode's 500 floor, so tap mode never heard anyone. 30 dB doubles it with headroom
  // to spare, and the floor drops to 200 (the noise estimate still sets the threshold
  // above it in a loud room).
  b.codec.mic_gain_db = 30.0f;
  b.codec.vad_min_rms = 200.0f;
  b.touch.enabled = true;
  b.touch.ppi = 315;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Ft5x06;  // the FT3168 sends the same report
  b.touch.addr = 0x38;
  b.touch.rst = 9;
  b.touch.int_gpio = 38;  // pulses low on a report: reads follow it, and a dozing chip is left alone
  b.touch.width = 410;
  b.touch.height = 502;
  b.touch.offset_y = 8;     // touch reports glass rows; the UI starts at row 8
  // Bluetooth prevents light sleep. Keep the FT3168 on its normal edge interrupt
  // so a screen-off tap does not depend on a sleep-exit callback.
  b.axp2101 = true;
  b.rtc.enabled = true;  // PCF85063 at 0x51 on the shared bus keeps UTC across power loss
  // PWR reaches only the AXP2101 (PWRON): its short press is read there. Holding it
  // keeps the PMIC's own power behaviour.
  b.axp_power_key = true;
  b.buttons = {0, -1, -1, -1};  // BOOT is TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  // On battery the percent follows a discharge curve measured on the watch's cell;
  // charging keeps the AXP2101's gauge (no charge curve).
  b.battery_curve = hg::kAmoled206Curve;
  // Phone app link over Bluetooth LE (docs/hardware-validation.md#bluetooth). NimBLE
  // outgrows partitions.csv's 1.9 MB app slots, so this board uses partitions-16mb.csv.
  b.bluetooth = true;
  return b;
}
#elif CONFIG_HG_BOARD_AMOLED_216
// Waveshare ESP32-S3-Touch-AMOLED-2.16 development board (SKU 33969): square
// 480x480 AMOLED (CO5300, QSPI), CST9220 touch, ES8311 + ES7210 codecs (two
// microphones with echo cancellation), AXP2101 PMIC with a battery header,
// PWR on the AXP2101, GPIO18 as KEY3, BOOT. No TCA9554 expander.
// Pins from Waveshare esp32_s3_touch_amoled_2_16 BSP 2.0.1 (commit 63ac675).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.amoled.enabled = true;
  b.amoled.width = 480;
  b.amoled.height = 480;    // square glass, no round corners
  b.amoled.cs = 12;
  b.amoled.sclk = 38;
  b.amoled.d0 = 4;
  b.amoled.d1 = 5;
  b.amoled.d2 = 6;
  b.amoled.d3 = 7;
  b.amoled.rst = 39;
  b.amoled.gap_x = 0;       // the controller RAM is exactly 480 wide
  b.amoled.gap_y = 0;
  b.amoled.panel = AmoledPanel::Co5300_480;
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 42;
  b.codec.bclk = 9;
  b.codec.ws = 45;
  b.codec.dout = 8;
  b.codec.din = 10;
  b.codec.pa = 46;
  b.codec.speaker_pa = true;  // the amplifier draws power only while sound plays
  b.touch.enabled = true;
  b.touch.ppi = 314;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst9217;  // the CST9220 sends the same report
  b.touch.addr = 0x5A;
  b.touch.rst = 40;
  b.touch.int_gpio = 11;
  b.touch.width = 480;
  b.touch.height = 480;
  // MADCTL 0xA0 turns the picture; the BSP turns touch to match with
  // mirror_y then swap_xy (bsp_display_start's touch_flags).
  b.touch.mirror_y = true;
  b.touch.swap_xy = true;
  b.axp2101 = true;
  b.rtc.enabled = true;  // PCF85063 at 0x51 on the shared bus keeps UTC across power loss
  b.axp_power_key = true;
  b.buttons = {0, -1, -1, -1};  // BOOT is TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_ESP_MOSAICO
// Espressif ESP-Mosaico, CoreBoard V1.2 only (V1.0 swaps the LCD reset and clock
// pins, keeps the codec on a switched supply and puts the I2C bus on GPIO 0/1).
// ESP32-S31 (16 MB in-package PSRAM), 16 MB flash, square 480x480 CO5300 AMOLED
// over QSPI, CST9220 touch, one ES8311 at 0x19 for the analog microphone and the
// NS4150B speaker amplifier. VCC_PW (GPIO 60, active low) switches the 3.3 V rail
// behind the panel, the touch controller and the expansion modules; the codec has
// its own LDO. The POWER key reaches only the SAM8108 power switch.
// Pins: Espressif esp-mosaico-bsp at commit d1eef04 (include/bsp/esp_mosaico.h and
// onboard/*.c) and the esp-brookesia esp_mosaico_v1_2 board files at commit ff6e05f.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  // The BSP sweeps VCC_PW over 50 ms so the high-side switch opens slowly, and
  // waits 10 ms before it talks to the codec.
  b.power_rails[0] = {60, false, 50};
  b.power_rails_settle_ms = 10;
  b.amoled.enabled = true;
  b.amoled.width = 480;
  b.amoled.height = 480;  // square glass
  b.amoled.cs = 50;
  b.amoled.sclk = 42;
  b.amoled.d0 = 36;
  b.amoled.d1 = 51;
  b.amoled.d2 = 35;
  b.amoled.d3 = 9;
  b.amoled.rst = 44;
  b.amoled.gap_x = 0;
  b.amoled.gap_y = 0;
  b.amoled.panel = AmoledPanel::Co5300_480;  // the BSP's vendor table matches it
  b.amoled.madctl = 0x00;  // the BSP keeps the panel unrotated, where the Waveshare 2.16 turns it
  b.i2c = {56, 3, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 54;
  b.codec.bclk = 37;
  b.codec.ws = 49;
  b.codec.dout = 52;  // chip to codec (the BSP's SDOUT)
  b.codec.din = 40;   // codec to chip (the BSP's DSIN)
  b.codec.pa = 45;
  b.codec.speaker_pa = true;  // the amplifier draws power only while sound plays
  b.codec.dac_addr = 0x19;
  b.codec.mic = MicCodec::Es8311;  // the same ES8311 is the microphone
  b.codec.mic_gain_db = 36.0f;     // esp-brookesia's recorder gain for this microphone; not measured here
  b.touch.enabled = true;
  b.touch.ppi = 314;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst9217;  // the CST9220 sends the same report
  b.touch.addr = 0x5A;
  b.touch.rst = -1;      // no reset line
  b.touch.int_gpio = 6;
  b.touch.width = 480;
  b.touch.height = 480;  // the BSP reads touch with no swap or mirror
  b.buttons = {7, -1, -1, -1};  // the Function (AI) key is TALK
  b.talk_label = "Function";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S31_TOUCH_LCD_43C
// Waveshare N16R16 board; not the ESP32-S3 model with the same display size.
// Hardware facts: waveshare_boards ea1460dd, board_devices/board_peripherals.yaml,
// cross-checked with the schematic in ESP32-S31-Touch-LCD-4.3C aeafb2ce (NOTICE).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 800;
  b.lcd.height = 480;
  b.lcd.swap_xy = b.lcd.mirror_x = b.lcd.mirror_y = b.lcd.invert = false;
  b.lcd.backlight = 47;
  b.lcd.backlight_invert = true;
  b.lcd.bus.type = LcdBus::Type::Rgb;
  b.lcd.rgb.controller = RgbController::St7262;
  b.lcd.rgb.de = 43;
  b.lcd.rgb.vsync = 45;
  b.lcd.rgb.hsync = 44;
  b.lcd.rgb.pclk = 40;
  const int rgb_data[16] = {8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 33, 34, 35, 36};
  for (int i = 0; i < 16; ++i) b.lcd.rgb.data[i] = rgb_data[i];
  b.lcd.rgb.swap_red_blue = false;
  b.lcd.rgb.pclk_hz = 26000000;
  b.lcd.rgb.bounce_rows = 0;  // as the vendor's configuration
  b.lcd.rgb.timings.hsync_pulse_width = 4;
  b.lcd.rgb.timings.hsync_back_porch = 8;
  b.lcd.rgb.timings.hsync_front_porch = 8;
  b.lcd.rgb.timings.vsync_pulse_width = 4;
  b.lcd.rgb.timings.vsync_back_porch = 8;
  b.lcd.rgb.timings.vsync_front_porch = 8;
  b.lcd.rgb.timings.pclk_active_neg = true;
  b.i2c = {0, 1, 400000};
  b.codec.enabled = true;
  b.codec.bclk = 37;
  b.codec.ws = 38;
  b.codec.dout = 39;
  b.codec.din = 42;
  b.codec.pa = 57;
  b.codec.speaker_pa = true;
  b.codec.speaker = SpeakerCodec::Es8389;
  b.codec.mic = MicCodec::Es8389;
  b.codec.dac_addr = 0x10;
  b.codec.dac_mclk = false;  // MCLK is not wired; the ES8389 uses BCLK
  b.codec.sample_rate = 48000;
  b.codec.mic_gain_db = 30.0f;  // vendor microphone example
  // Measured on one unit: a full-scale tone distorts 7-18% at 90% volume and up to 69% at
  // 100% without a reserve, 2-9% at 80%.
  b.codec.amp_reserve_db = 7.0f;
  b.touch.enabled = true;
  b.touch.controller = TouchController::Gt911;
  b.touch.addr = 0x5D;  // begin_gt911 probes both reset-selected addresses
  b.touch.rst = 46;
  b.touch.int_gpio = 2;
  b.touch.width = 800;
  b.touch.height = 480;
  b.touch.ppi = 217;  // estimate from the 4.3-inch diagonal
  b.rtc = {true, 0x51};
  b.bq27220 = true;
  // microSD on SDMMC slot 0; GPIO 56 low powers the card.
  b.sd = {true, 24, 25, 20, 21, 22, 23};
  b.power_rails[0] = {56, false};
  b.buttons = {61, -1, -1, -1};  // BOOT shares RS485 RTS; RS485 is not used
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_185C_V2
// Rev2.0 only. Pins and RMNM audio packing: Waveshare factory demo and V2
// schematic, pinned sources in docs/hardware.md. Not compatible with V1.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::St77916;
  b.lcd.width = b.lcd.height = 360;
  b.lcd.swap_xy = b.lcd.mirror_x = b.lcd.mirror_y = false;
  b.lcd.round = true;
  b.lcd.sclk = 40;
  b.lcd.mosi = 46;
  b.lcd.d1 = 45;
  b.lcd.d2 = 42;
  b.lcd.d3 = 41;
  b.lcd.cs = 21;
  b.lcd.backlight = 5;
  b.lcd.spi_mhz = 80;
  b.i2c = {11, 10, 400000};
  b.expander_reset.mask = 0x03;  // P0 touch reset, P1 LCD reset (EXIO1/EXIO2 in the demo)
  b.codec.enabled = true;
  b.codec.mclk = 2;
  b.codec.bclk = 48;
  b.codec.ws = 38;
  b.codec.dout = 47;
  b.codec.din = 39;
  b.codec.pa = 15;
  b.codec.stereo32 = true;
  b.codec.rmnm_mics = true;
  b.codec.speaker_pa = true;
  b.codec.dac_mclk = false;     // the factory demo clocks the ES8311 from BCLK
  b.codec.es7210_mics = 0x0f;   // MIC1 playback reference, MIC2/MIC4 microphones
  b.touch.enabled = true;
  b.touch.ppi = 195;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;
  b.touch.width = b.touch.height = 360;
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_146
// Waveshare ESP32-S3-Touch-LCD-1.46. The 1.46B and 1.46C share this pin table.
// Round 412x412 SPD2010 over QSPI, SPD2010 touch, I2S microphone, PCM5101.
// Pins: docs/hardware.md#waveshare-esp32-s3-touch-lcd-146.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Spd2010;
  b.lcd.width = b.lcd.height = 412;
  b.lcd.swap_xy = b.lcd.mirror_x = b.lcd.mirror_y = false;
  b.lcd.invert = false;  // Espressif's QSPI example does not turn inversion on
  b.lcd.round = true;
  b.lcd.sclk = 40;
  b.lcd.mosi = 46;
  b.lcd.d1 = 45;
  b.lcd.d2 = 42;
  b.lcd.d3 = 41;
  b.lcd.cs = 21;
  b.lcd.backlight = 5;  // active high
  b.lcd.spi_mhz = 20;   // Espressif's QSPI example. The factory header uses 80 MHz in mode 0.
  b.i2c = {11, 10, 400000};
  b.expander_reset.addr = 0x20;
  b.expander_reset.mask = 0x03;  // EXIO1 touch reset is bit 0, EXIO2 LCD reset is bit 1
  b.mic = {true, 15, 2, 39, false, true};  // SCK 15, WS 2, SD 39. Not PDM. L/R is tied to 3V3.
  b.speaker = {true, 48, 38, 47, true};     // PCM5101 BCK 48, LRCK 38, DIN 47. No MCLK pin: needs slot32.
  b.touch.enabled = true;
  b.touch.ppi = 282;  // 412 px diameter / 1.46 in (see TouchConfig::ppi)
  b.touch.controller = TouchController::Spd2010;
  b.touch.addr = 0x53;
  b.touch.int_gpio = 4;
  b.touch.width = b.touch.height = 412;
  // GPIO 7 held high keeps the board powered from the battery. A short press
  // on GPIO 6 turns the screen off and on. Holding it releases the latch.
  // GPIO 8 reads the cell through a divider of three.
  b.latch_power = {true, 8, 7, -1};
  b.latch_power.key = 6;
  b.latch_power.usb_external_power = true;
  b.buttons = {0, -1, -1, -1};  // wiki lists BOOT and does not print the GPIO
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_SENSECAP_WATCHER
// Seeed Studio SenseCAP Watcher W1-A, revision v0.2. Round 412x412 SPD2010
// QSPI display, SPD2010 touch, ES8311 + ES7243E audio, PCA9535 expander.
// Pins: docs/hardware.md#sensecap-watcher-w1-a.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Spd2010;
  b.lcd.width = b.lcd.height = 412;
  b.lcd.swap_xy = b.lcd.mirror_x = b.lcd.mirror_y = false;
  b.lcd.invert = false;
  b.lcd.round = true;
  b.lcd.sclk = 7;
  b.lcd.mosi = 9;
  b.lcd.d1 = 1;  // the BSP also names GPIO 1 as D/C; in QSPI mode it is DATA1, so no D/C pin
  b.lcd.d2 = 14;
  b.lcd.d3 = 13;
  b.lcd.cs = 45;
  b.lcd.backlight = 8;  // active high
  b.lcd.spi_mhz = 40;
  b.i2c = {47, 48, 400000};
  b.touch.enabled = true;
  b.touch.controller = TouchController::Spd2010;
  b.touch.addr = 0x53;
  b.touch.width = b.touch.height = 412;
  b.touch.ppi = 282;  // estimate (see TouchConfig::ppi)
  b.touch.bus = {39, 38, 400000};
  b.touch.int_expander_bit = 5;  // INT is PCA9535 P0.5, read with the wheel button
  b.codec.enabled = true;
  b.codec.mclk = 10;
  b.codec.bclk = 11;
  b.codec.ws = 12;
  b.codec.dout = 16;
  b.codec.din = 15;
  b.codec.mic = MicCodec::Es7243e;
  b.codec.mic_addr = 0x14;        // 7-bit; the BSP probes an older ES7243 at 0x13 first
  b.codec.mic_right_slot = true;  // the BSP and xiaozhi read the right slot
  b.codec.mic_gain_db = 27.0f;
  // PCA9535 at 0x21 (A0 high): P0 inputs (charge, standby, USB power, wheel button,
  // SD detect, touch INT), P1 supply switches.
  b.expander_levels.enabled = true;
  b.expander_levels.pca9535 = true;
  b.expander_levels.addr = 0x21;
  // P1.1 LCD, P1.2 system, P1.4 codec and amplifier, P1.7 battery ADC divider. The BSP
  // also powers the SD slot (P1.0), the Himax AI chip (P1.3) and Grove (P1.6), which this
  // profile doesn't use: they are switched off, since the PCA9535 keeps whatever the
  // previous firmware left on across a reset of the S3.
  b.expander_levels.startup_high = 0x9600;
  b.expander_levels.low = 0x4900;  // P1.0 microSD, P1.3 Himax, P1.6 Grove off
  b.expander_levels.power_hold = 0x0400;  // P1.2 keeps the battery supply on
  b.pwr_key = {true, 0x21, 3, false};     // wheel button, PCA9535 P0.3, active low
  b.pwr_key.bus = b.i2c;                  // the expander is on the general bus, not touch's
  // A and B swapped from the BSP order: the owner found the scroll backwards. Swap back to reverse.
  b.encoder = {42, 41, false};
  b.encoder.steps_per_detent = 2;  // Seeed's knob driver rests at A = B: a detent every half cycle
  b.latch_power.enabled = true;
  b.latch_power.adc = 3;
  b.latch_power.mv_ratio = 4;  // (62 k + 20 k) / 20 k = 4.1, rounded down as the BSP does
  b.talk_label = "Hold screen";
  b.cancel_label = "Wheel button";
  return b;
}
#elif CONFIG_HG_BOARD_WS_KNOB_LCD_18
// Waveshare ESP32-S3-Knob-Touch-LCD-1.8: round 360x360 SH8601 QSPI LCD, CST816S
// touch, one PDM microphone, rotary encoder, battery + DRV2605 haptics. This port
// doesn't drive the PCM5100A headphone DAC, so it is display + microphone only:
// replies are shown as text, never spoken. Pins: Waveshare's ESP-IDF demo
// (08_LVGL_Test, 04_Encoder_Test and 07_Audio_Test user_config.h); see NOTICE.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Sh8601;  // the 1.8" round glass is SH8601, not ST77916
  b.lcd.width = b.lcd.height = 360;
  b.lcd.swap_xy = b.lcd.mirror_x = b.lcd.mirror_y = false;
  b.lcd.round = true;
  b.lcd.font_scale = 2;  // the 360x360 round glass picks scale 1 automatically; double it for readability
  b.lcd.sclk = 13;
  b.lcd.mosi = 15;
  b.lcd.d1 = 16;
  b.lcd.d2 = 17;
  b.lcd.d3 = 18;
  b.lcd.cs = 14;
  b.lcd.rst = 21;
  b.lcd.backlight = 47;
  b.lcd.spi_mhz = 80;
  b.i2c = {11, 12, 400000};
  b.mic = {true, 45, -1, 46, true};  // PDM mic: CLK 45, DATA 46 (sck=45 sd=46, ws unused)
  b.touch.enabled = true;
  b.touch.ppi = 200;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;
  b.touch.rst = 10;
  b.touch.int_gpio = 9;
  b.touch.width = b.touch.height = 360;
  b.encoder = {8, 7, true};  // knob ring: one pulse per detent, channel = direction
  b.buttons = {0, -1, -1, -1};  // BOOT also works as TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_147
// Waveshare ESP32-S3-Touch-LCD-1.47: native 172x320 JD9853, used landscape
// (320x172) on the ST7789 SPI path. The column offset 34 follows the axis
// swap onto the short side. AXS5106L touch. No microphone, speaker or codec,
// so replies stay on the glass and typed messages go out the USB console.
// Battery ADC and the microSD slot stay off.
// Pins: docs/hardware.md#waveshare-esp32-s3-touch-lcd-147
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 320;
  b.lcd.height = 172;
  b.lcd.swap_xy = true;
  // Portrait needed mirror_x so text read left to right. After the axis swap
  // that same bit mirrors the landscape picture, so it stays off.
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = false;  // Waveshare's Arduino demo constructs this glass with IPS off
  // After the axis swap the 34-column window is the logical Y offset.
  b.lcd.gap_x = 0;
  b.lcd.gap_y = 34;
  // 320x172 still picks scale 1 on its own (the short side). Double it. The
  // hero was the 144 px bitmap; 64 is the stock size under half of that.
  b.lcd.font_scale = 2;
  b.lcd.mascot_px = 64;
  b.lcd.mosi = 39;
  b.lcd.sclk = 38;
  b.lcd.cs = 21;
  b.lcd.dc = 45;
  b.lcd.rst = 40;
  b.lcd.backlight = 46;
  b.i2c = {42, 41, 400000};
  b.touch.enabled = true;
  b.touch.ppi = 247;  // sqrt(172^2 + 320^2) / 1.47
  b.touch.controller = TouchController::Axs5106;
  b.touch.addr = 0x63;
  b.touch.rst = 47;
  b.touch.int_gpio = 48;
  b.touch.width = 320;
  b.touch.height = 172;
  b.touch.swap_xy = true;  // the report is still native 172x320; exchange into landscape
  b.touch.mirror_x = false;  // same axis as the panel, so a tap lands on the drawn pixel
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_LCD_154
// Waveshare ESP32-S3-LCD-1.54 (SKUs 33866/33867, the non-touch version): 1.54"
// 240x240 ST7789 over SPI, ES8311 speaker DAC + ES7210 microphone ADC on one
// duplex I2S bus, NS4150B amplifier, QMI8658 IMU, BOOT/PLUS/PWR keys.
// Pins: docs/hardware.md#waveshare-esp32-s3-lcd-154 (Waveshare's factory demo).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;
  b.lcd.gap_x = 0;
  b.lcd.gap_y = 0;
  b.lcd.mosi = 39;
  b.lcd.sclk = 38;
  b.lcd.cs = 21;
  b.lcd.dc = 45;
  b.lcd.rst = 40;
  b.lcd.backlight = 46;
  b.i2c = {42, 41, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 8;
  b.codec.bclk = 9;
  b.codec.ws = 10;
  b.codec.dout = 12;
  b.codec.din = 11;
  b.codec.pa = 7;
  // R27/R32 divide VBAT by three. BAT_EN is high to keep battery power on;
  // CHG_STAT is low while charging. PWR remains part of the power circuit.
  b.latch_power = {true, 1, 2, 3};
  // No USB-status input: report external power from CHG_STAT or a USB host.
  b.latch_power.usb_external_power = true;
  // PWR also reads low on GPIO5 while pressed (Waveshare's factory demo powers
  // off when it is held).
  b.latch_power.key = 5;
  // The Touch-LCD-1.54 (SKUs 33868/33869) adds a CST816 on the same I2C bus,
  // reset on GPIO47 (Waveshare's factory demo). On the non-touch SKUs nothing
  // answers at 0x15 and the touchscreen is reported absent.
  b.touch.enabled = true;
  b.touch.ppi = 220;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;
  b.touch.rst = 47;
  b.touch.width = b.touch.height = 240;
  b.buttons = {0, 4, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "PLUS";
  b.light_sleep = true;  // dozing on battery; keep_pins_through_sleep holds the latch and panel
  return b;
}
#elif CONFIG_HG_BOARD_WS_ESP32S3_TOUCH_LCD_183
// Waveshare ESP32-S3-Touch-LCD-1.83 (SKUs 32790/32791): ESP32-S3R8, 16 MB flash,
// 1.83" 240x284 ST7789P over SPI, CST816D touch on the codec I2C bus, ES8311
// speaker and ES7210 microphones, AXP2101. The IMU, RTC and TF card stay off.
// Pins: docs/hardware.md#waveshare-esp32-s3-touch-lcd-183
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 284;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;
  b.lcd.gap_x = 0;
  b.lcd.gap_y = 0;
  b.lcd.mosi = 7;
  b.lcd.sclk = 6;
  b.lcd.cs = 5;
  b.lcd.dc = 4;
  b.lcd.rst = 38;
  b.lcd.backlight = 40;
  b.lcd.backlight_invert = false;
  b.lcd.spi_mhz = 24;
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 16;
  b.codec.bclk = 9;
  b.codec.ws = 45;
  b.codec.dout = 8;
  b.codec.din = 10;
  b.codec.pa = 46;
  b.touch.enabled = true;
  b.touch.ppi = 203;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;
  b.touch.rst = 39;  // INT on GPIO 13; the CST816 driver polls
  b.touch.width = 240;
  b.touch.height = 284;
  b.axp2101 = true;
  b.axp_audio_supply = true;  // ALDO1 at 3.3 V supplies the microphone
  // PWR reaches the AXP2101. A short press turns the screen off and on.
  b.axp_power_key = true;
  b.buttons = {0, -1, -1, -1};  // BOOT is TALK
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_BOX3
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Box3;
  b.lcd.width = 320;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = true;
  b.lcd.invert = false;
  b.lcd.mosi = 6;
  b.lcd.sclk = 7;
  b.lcd.cs = 5;
  b.lcd.dc = 4;
  b.lcd.rst = 48;
  b.lcd.reset_active_high = true;
  b.lcd.backlight = 47;
  b.i2c = {8, 18, 400000};
  b.codec = {true, 2, 17, 45, 15, 16, 46};
  b.touch.enabled = true;
  b.touch.ppi = 167;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Box3;
  b.touch.int_gpio = 3;  // Box3 wires the touch IRQ to GPIO3
  b.touch.width = 320;
  b.touch.height = 240;
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_ESP32S3_BOX
// Original ESP32-S3-BOX: 2.4" ST7789, TT21100, ES8311 + ES7210. 16 MB flash,
// 8 MB octal PSRAM. Reset is active low and shared with touch. Backlight is
// GPIO 45; I2S word select is GPIO 47. Mute (GPIO 1), the touch home button
// and the ICM-42607-P stay unused.
// Pins: docs/hardware.md#esp32-s3-box
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::St7789;
  b.lcd.width = 320;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = true;
  b.lcd.invert = false;
  b.lcd.bgr = true;
  b.lcd.mosi = 6;
  b.lcd.sclk = 7;
  b.lcd.cs = 5;
  b.lcd.dc = 4;
  b.lcd.rst = 48;
  b.lcd.backlight = 45;
  b.lcd.spi_mhz = 40;
  b.i2c = {8, 18, 400000};
  b.codec = {true, 2, 17, 47, 15, 16, 46};
  b.touch.enabled = true;
  b.touch.ppi = 167;  // 320x240 across a 2.4 inch diagonal
  b.touch.controller = TouchController::Box3;  // probe takes TT21100 at 0x24 and mirrors X
  b.touch.int_gpio = 3;
  b.touch.width = 320;
  b.touch.height = 240;
  b.buttons = {0, -1, -1, -1};  // BOOT is TALK. GPIO 1 is the hardware mute.
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_ESP32S3_KORVO_2
// ESP32-S3-Korvo-2 with the LCD sub-board: 2.4" ILI9341, GT911 or TT21100,
// ES8311 + ES7210. 16 MB flash, 8 MB octal PSRAM. Chip select, reset, backlight
// and the LCD/touch enable are TCA9554 outputs, not ESP32 GPIOs. ADC buttons,
// the camera, the microSD card and the expander LEDs stay off. GPIO 0 is MOSI,
// so BOOT is not a talk button.
// Pins: docs/hardware.md#esp32-s3-korvo-2
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Ili9341;
  b.lcd.width = 320;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = true;
  b.lcd.invert = false;
  b.lcd.bgr = true;
  b.lcd.mosi = 0;
  b.lcd.sclk = 1;
  b.lcd.cs = -1;
  b.lcd.dc = 2;
  b.lcd.rst = -1;
  b.lcd.backlight = -1;
  b.lcd.spi_mhz = 40;
  b.i2c = {17, 18, 400000};
  b.codec = {true, 16, 9, 45, 8, 10, 48};
  // Pin 3 (0x08) is LCD_EN and TOUCH_EN, active low. Pin 2 (0x04) is reset,
  // active low. Pin 1 (0x02) is the backlight, active high, on or off only.
  b.expander_levels.enabled = true;
  b.expander_levels.low = 0x08;
  b.expander_levels.reset = 0x04;
  b.expander_levels.backlight = 0x02;
  b.touch.enabled = true;
  b.touch.ppi = 167;  // 320x240 across a 2.4 inch diagonal
  b.touch.controller = TouchController::Box3;  // GT911 at 0x5d, else TT21100 at 0x24
  b.touch.mirror_x = true;
  b.touch.width = 320;
  b.touch.height = 240;
  b.buttons = {-1, -1, -1, -1};
  b.talk_label = "Hold screen";
  b.cancel_label = "Swipe down";
  // GPIO 6 is ADC1 channel 5. The divider is 4. No charge pin and no latch.
  b.latch_power = {true, 6, -1, -1, -1, 4};
  b.latch_power.power_off_supported = false;
  b.latch_power.usb_external_power = true;
  return b;
}
#elif CONFIG_HG_BOARD_LCDWIKI_ES3C28P
// LCDWIKI ES3C28P (QDtech): 2.8" 240x320 IPS ILI9341V over SPI, FT6336G touch,
// one ES8311 for the speaker and the analog MEMS microphone. 16 MB QSPI flash,
// 8 MB octal PSRAM. The touch, the codec and the I2C header share one bus.
// Freenove's ESP32-S3 2.8" display uses the same pin map. The panel's reset is
// CHIP_PU, shared with the ESP32-S3, so it has no GPIO. The RGB LED on GPIO 42
// is an addressable part, not a plain GPIO LED, so it stays off.
// Pins: docs/hardware.md#lcdwiki-es3c28p
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  // GPIO 1 enables the speaker amplifier, active low. CodecAudioConfig::pa is
  // active high, so hold it low from boot as a rail: the amplifier stays on,
  // as it does on boards whose pa goes through esp_codec_dev.
  b.power_rails[0] = {1, false};
  b.power_rails_settle_ms = 10;
  // Portrait, so touch needs no axis swap (the FT5x06 path applies no swap or
  // mirror). Upstream runs landscape with swap_xy alone, so the unflagged scan is
  // a reflection: portrait needs mirror_x (the usual ILI9341 MX | BGR).
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Ili9341;
  b.lcd.width = 240;
  b.lcd.height = 320;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;  // IPS glass; upstream inverts too
  b.lcd.bgr = true;
  b.lcd.mosi = 11;
  b.lcd.sclk = 12;
  b.lcd.cs = 10;
  b.lcd.dc = 46;
  b.lcd.rst = -1;
  b.lcd.backlight = 45;
  b.lcd.spi_mhz = 20;  // upstream's clock for this panel
  b.i2c = {16, 15, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 4;
  b.codec.bclk = 5;
  b.codec.ws = 7;
  b.codec.dout = 8;
  b.codec.din = 6;
  b.codec.pa = -1;  // see power_rails above
  b.codec.mic = MicCodec::Es8311;
  // Measured on the board: at the default 24 dB, speech peaked near -40 dBFS
  // (RMS about -53 dBFS) over a -78 dBFS floor, so a loopback was inaudible.
  // 42 dB is the ES8311's top ADC scale step.
  b.codec.mic_gain_db = 42.0f;
  b.touch.enabled = true;
  b.touch.controller = TouchController::Ft5x06;
  b.touch.addr = 0x38;
  b.touch.rst = 18;
  b.touch.int_gpio = 17;
  b.touch.width = 240;
  b.touch.height = 320;
  b.touch.ppi = 143;  // 240x320 across a 2.8 inch diagonal
  b.buttons = {0, -1, -1, -1};  // BOOT
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  // GPIO 9 is ADC1 channel 8, behind a 200k/200k divider. No charge pin and no latch.
  b.latch_power = {true, 9, -1, -1, -1, 2};
  b.latch_power.power_off_supported = false;
  b.latch_power.usb_external_power = true;
  return b;
}
#elif CONFIG_HG_BOARD_CORES3
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.cores3 = true;
  b.axp2101 = true;
  b.i2c = {12, 11, 400000};
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::CoreS3;
  b.lcd.width = 320;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;
  b.lcd.bgr = true;  // CoreS3 BSP display.h: LCD_RGB_ELEMENT_ORDER_BGR
  b.lcd.mosi = 37;
  b.lcd.sclk = 36;
  b.lcd.cs = 3;
  b.lcd.dc = 35;
  b.codec = {true, 0, 34, 33, 13, 14, -1};
  b.codec.speaker = SpeakerCodec::Aw88298;
  b.touch.enabled = true;
  b.touch.ppi = 200;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Ft5x06;
  b.touch.addr = 0x38;
  b.touch.width = 320;
  b.touch.height = 240;
  b.talk_label = "Hold screen";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_STICKS3
// M5Stack StickS3: 1.14" 135x240 ST7789P3 used in landscape, one ES8311 doing
// both directions on a duplex I2S bus, KEY1 (GPIO11) and KEY2 (GPIO12). The
// M5PM1 on the internal I2C bus switches the LCD rail (its GPIO2) and the
// AW8737 amplifier (its GPIO3), reads the battery and shuts down: StickS3Board.
// A BMI270 at 0x68 gives face-down sleep.
// Pins: docs.m5stack.com/en/core/StickS3, and M5GFX/M5Unified's StickS3 setup.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.sticks3 = true;
  b.i2c = {47, 48, 400000};
  b.imu.enabled = true;
  b.imu.chip = ImuChip::Bmi270;
  b.imu.addr = 0x68;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 135;
  b.lcd.swap_xy = true;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;
  // The ST7789's 240x320 RAM around the 135x240 glass, after the axis swap.
  b.lcd.gap_x = 40;
  b.lcd.gap_y = 53;
  b.lcd.mosi = 39;
  b.lcd.sclk = 40;
  b.lcd.cs = 41;
  b.lcd.dc = 45;
  b.lcd.rst = 21;
  b.lcd.backlight = 38;
  b.codec.enabled = true;
  b.codec.mclk = 18;
  b.codec.bclk = 17;
  b.codec.ws = 15;
  b.codec.dout = 14;
  b.codec.din = 16;
  b.codec.mic = MicCodec::Es8311;
  b.codec.dac_mclk = false;  // the vendor runs the ES8311 from BCLK
  b.buttons = {11, 12, -1, -1};
  b.talk_label = "KEY1";
  b.cancel_label = "KEY2";
  return b;
}
#elif CONFIG_HG_BOARD_STOPWATCH
// M5Stack StopWatch (SKU C152): ESP32-S3R8, 16 MB flash, 8 MB octal PSRAM, a round
// 1.75" 466x466 CO5300 over QSPI, CST820 touch, one ES8311 for the speaker and the
// microphone, a blue and a yellow key. The panel, the touch controller, the codec
// and the AW8737A amplifier have no ESP32 pin for power or reset: the M5IOE1
// expander switches and resets them and the M5PM1 measures the cell and reads the
// red key (StopWatchBoard). A BMI270 at 0x68 gives face-down sleep and an RX8130CE
// at 0x32 keeps the time. The touch interrupt (GPIO 13), the panel's tearing line
// (GPIO 38) and the vibration motor are unused.
// Pins: docs/hardware.md#m5stack-stopwatch
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.stopwatch = true;
  b.i2c = {47, 48, 400000};
  b.imu.enabled = true;
  b.imu.chip = ImuChip::Bmi270;
  b.imu.addr = 0x68;
  // Measured on the watch: flat face up reads sensor z +1 g, standing on its left edge
  // sensor y +1 g, standing on its top edge sensor x +1 g.
  b.imu.x_from = 1; b.imu.y_from = 0; b.imu.z_from = 2;
  b.imu.x_sign = 1; b.imu.y_sign = -1; b.imu.z_sign = 1;
  b.rtc.enabled = true;  // RX8130CE: keeps UTC while the cell has charge, also switched off
  b.rtc.chip = RtcChip::Rx8130;
  b.rtc.addr = 0x32;
  b.battery_curve = hg::kStopWatchCurve;
  b.battery_charge_curve = hg::kStopWatchChargeCurve;
  b.amoled.enabled = true;
  b.amoled.width = 466;
  b.amoled.height = 466;
  b.amoled.cs = 39;
  b.amoled.sclk = 40;
  b.amoled.d0 = 41;
  b.amoled.d1 = 42;
  b.amoled.d2 = 46;
  b.amoled.d3 = 45;
  b.amoled.gap_x = 6;  // the controller's RAM is 480 wide; the glass starts at column 6
  b.amoled.qspi_mhz = 40;
  b.amoled.round = true;
  b.amoled.panel = AmoledPanel::Co5300_466;
  b.codec.enabled = true;
  b.codec.mclk = 18;
  b.codec.bclk = 17;
  b.codec.ws = 15;
  b.codec.dout = 21;
  b.codec.din = 16;
  b.codec.mic = MicCodec::Es8311;
  // The AW8737A runs from the cell, or USB less a diode: 3.3 to 4.8 V. The lowest is assumed.
  b.codec.amp_supply_v = 3.3f;
  // Speech through this microphone measures 300-800 RMS per block at the usual 24 dB and
  // room noise 25-100, both below 3.4 kHz: under tap mode's default floor of 500 most
  // speech counted as silence and a recording ended after 900 ms mid-sentence.
  b.codec.vad_min_rms = 180.0f;
  // Measured on recordings from one unit, levels below 3.4 kHz: speech is over this floor for
  // 20-43% of a recording, room noise for under 200 ms in 8 of 10 silent ones.
  b.codec.drop_silent_recordings = true;
  b.touch.enabled = true;
  b.touch.controller = TouchController::Cst816;  // the CST820 sends the same report
  b.touch.addr = 0x15;
  b.touch.width = 466;
  b.touch.height = 466;
  b.touch.ppi = 266;  // estimate (see TouchConfig::ppi): 466 px across the 1.75" diameter
  b.buttons = {1, 2, -1, -1};  // blue (KEYB) talks, yellow (KEYA) cancels
  b.talk_label = "Blue";
  b.cancel_label = "Yellow";
  return b;
}
#elif CONFIG_HG_BOARD_T_DISPLAY_S3
// LilyGO T-Display-S3: 1.9" 170x320 ST7789 on an 8-bit i80 parallel bus, BOOT
// (GPIO 0) and Button2 (GPIO 14), battery ADC on GPIO 4 behind a 1:2 divider.
// GPIO 15 gates the panel's peripheral rail and must be high before the display
// is initialised, or the screen stays dark on battery.
// Pins: docs/hardware.md#lilygo-t-display-s3 (LilyGO's own examples).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 320;
  b.lcd.height = 170;
  b.lcd.swap_xy = true;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = true;
  b.lcd.invert = true;
  b.lcd.gap_x = 0;
  b.lcd.gap_y = 35;
  b.lcd.cs = 6;
  b.lcd.dc = 7;
  b.lcd.rst = 5;
  b.lcd.backlight = 38;
  b.lcd.bus.type = LcdBus::Type::I80;
  b.lcd.bus.data[0] = 39;
  b.lcd.bus.data[1] = 40;
  b.lcd.bus.data[2] = 41;
  b.lcd.bus.data[3] = 42;
  b.lcd.bus.data[4] = 45;
  b.lcd.bus.data[5] = 46;
  b.lcd.bus.data[6] = 47;
  b.lcd.bus.data[7] = 48;
  b.lcd.bus.wr = 8;
  b.lcd.bus.pclk_mhz = 16;
  b.latch_power = {true, 4, 15, -1, 38, 2, 4300, false};
  b.buttons = {0, 14, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "B2";
  return b;
}
#elif CONFIG_HG_BOARD_AIPI_LITE
// AIPI Lite (Xorigin): 128x128 ST7789-family SPI panel, one ES8311 codec doing
// both directions on a single duplex I2S bus, BOOT (GPIO42) and power (GPIO1)
// keys, and a power latch on GPIO10.
// Pins: xiaozhi-esp32 board xorigin/aipi-lite (upstream mapping).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 128;
  b.lcd.height = 128;
  b.lcd.swap_xy = true;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = false;
  b.lcd.invert = false;
  b.lcd.gap_x = 0;
  b.lcd.gap_y = 0;
  b.lcd.mosi = 17;
  b.lcd.sclk = 16;
  b.lcd.cs = 15;
  b.lcd.dc = 7;
  b.lcd.rst = 18;
  b.lcd.backlight = 3;
  b.lcd.bgr = true;      // upstream drives the panel in BGR order
  b.lcd.spi_mhz = 20;    // and at 20 MHz
  b.i2c = {5, 4, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 6;
  b.codec.bclk = 14;
  b.codec.ws = 12;
  b.codec.dout = 11;
  b.codec.din = 13;
  b.codec.pa = 9;
  b.codec.mic = MicCodec::Es8311;
  // Power rail: GPIO10 must latch high before the ES8311 on I2C answers. The
  // battery divider on GPIO2 (ADC1_CH1) is not measured yet, and upstream reads
  // the GPIO8 charge signal active-high where LatchPower expects active-low, so
  // neither is reported for now.
  b.latch_power = {true, -1, 10, -1};
  b.buttons = {42, 1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "PWR";
  return b;
}
#elif CONFIG_HG_BOARD_ESP_VOCAT
// Espressif ESP-VoCat v1.2: ESP32-S3-WROOM-1 (16 MB flash, 16 MB octal PSRAM),
// round 1.85" 360x360 ST77916 over QSPI, CST816S touch, ES8311 DAC into an
// NS4150B amplifier, ES7210 with two microphones on MIC1/MIC2 (MIC3 carries the
// speaker loopback, unused here). v1.0 boards wire audio and LCD reset
// differently and are not supported.
// Pins: esp-bsp bsp/esp_vocat and Espressif's v1.2 schematic, pinned in
// docs/hardware.md#esp-vocat.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  // GPIO9 low switches the LCD/SD 3.3 V rail on (P-FET); GPIO48 high enables
  // the codec supply. Both must be on before the panel, touch and codecs start.
  b.power_rails[0] = {9, false};
  b.power_rails[1] = {48, true};
  b.power_rails_settle_ms = 20;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::St77916;
  b.lcd.st77916_panel = St77916Panel::Vocat;
  b.lcd.width = b.lcd.height = 360;
  b.lcd.swap_xy = b.lcd.mirror_x = b.lcd.mirror_y = false;
  b.lcd.round = true;
  b.lcd.sclk = 18;
  b.lcd.mosi = 46;  // QSPI D0
  b.lcd.d1 = 13;
  b.lcd.d2 = 11;
  b.lcd.d3 = 12;
  b.lcd.cs = 14;
  b.lcd.rst = 47;
  b.lcd.reset_active_high = true;  // drives an inverting FET on LCD_RST
  b.lcd.backlight = 44;            // the UART0 RX pin; the console is USB-Serial-JTAG
  b.lcd.spi_mhz = 80;
  b.i2c = {2, 1, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 42;
  b.codec.bclk = 40;
  b.codec.ws = 39;
  b.codec.dout = 41;
  b.codec.din = 3;
  b.codec.pa = 15;
  b.touch.enabled = true;
  b.touch.ppi = 195;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;  // INT on GPIO 10; the CST816 driver polls
  b.touch.width = b.touch.height = 360;
  b.buttons = {0, -1, -1, -1};  // BOOT, under the base
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_SPOTPEAR_MUMA
// Spotpear ESP32-S3-1.54 "muma": ESP32-S3R8, 16 MB flash, 1.54" 240x240 ST7789
// over SPI, one ES8311 codec for both directions, CST816D touch on its own I2C
// bus, BOOT key and a power latch on GPIO3.
// Pins: xiaozhi-esp32 board spotpear/sp-esp32-s3-1.54-muma (upstream mapping).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 240;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;
  b.lcd.gap_x = 0;
  b.lcd.gap_y = 0;
  b.lcd.mosi = 2;
  b.lcd.sclk = 4;
  b.lcd.cs = 5;
  b.lcd.dc = 47;
  b.lcd.rst = 38;
  b.lcd.backlight = 42;
  b.lcd.backlight_invert = true;  // upstream drives the backlight PWM inverted
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 16;
  b.codec.bclk = 9;
  b.codec.ws = 45;
  b.codec.dout = 8;
  b.codec.din = 10;
  b.codec.pa = 46;
  b.codec.mic = MicCodec::Es8311;
  // The touch controller sits on a second I2C bus. Only the touch version has
  // it; the driver reports the touchscreen absent when nothing answers.
  b.touch.enabled = true;
  b.touch.ppi = 220;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;
  b.touch.bus = {11, 7, 400000};
  b.touch.rst = 6;
  b.touch.width = b.touch.height = 240;
  // GPIO3 high keeps the battery path on; upstream lowers it to shut down.
  // GPIO1 reads the battery through a divider by two (upstream's 1980..2480 raw
  // range at 12 dB is about 3.1..4.0 V at the cell), and GPIO41 reads high
  // while charging.
  b.latch_power = {true, 1, 3, 41};
  b.latch_power.mv_ratio = 2;
  b.latch_power.charging_active_high = true;
  b.latch_power.usb_external_power = true;
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  b.light_sleep = true;  // dozing on battery; keep_pins_through_sleep holds the latch and panel
  return b;
}
#elif CONFIG_HG_BOARD_SPOTPEAR_BOX128
// Spotpear ESP32-S3-1.28-BOX, the round robot: ESP32-S3R8, 16 MB flash, 1.28"
// 240x240 round GC9A01 over SPI, one ES8311 for both directions, CST816D touch
// on its own I2C bus, BOOT key, a power latch on GPIO3 and a battery divider.
// The muma's wiring with a round panel in place of the ST7789.
// Pins: xiaozhi-esp32 board spotpear/sp-esp32-s3-1.28-box at d91d682.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Gc9a01;
  b.lcd.gc9a01_panel = Gc9a01Panel::SpotpearBox128;
  b.lcd.width = b.lcd.height = 240;
  b.lcd.round = true;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = false;
  b.lcd.invert = true;
  b.lcd.bgr = true;
  b.lcd.mosi = 2;
  b.lcd.sclk = 4;
  b.lcd.cs = 5;
  b.lcd.dc = 47;
  b.lcd.rst = 38;
  b.lcd.backlight = 42;
  b.lcd.backlight_invert = true;
  b.i2c = {15, 14, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 16;
  b.codec.bclk = 9;
  b.codec.ws = 45;
  b.codec.dout = 8;
  b.codec.din = 10;
  b.codec.pa = 46;
  b.codec.mic = MicCodec::Es8311;
  b.touch.enabled = true;
  b.touch.ppi = 188;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;
  b.touch.addr = 0x15;
  b.touch.bus = {11, 7, 400000};
  b.touch.rst = 6;
  b.touch.width = b.touch.height = 240;
  // GPIO3 high keeps the battery path on; upstream lowers it to shut down.
  // GPIO1 reads the battery through a halving divider, and GPIO41 is high while
  // charging. Upstream's charge table (raw 1980-2480 at 12 dB) puts a full cell
  // near 4.0 V at that ratio; the ratio is not measured on a board yet.
  b.latch_power = {true, 1, 3, 41, -1, 2};
  b.latch_power.charging_active_high = true;
  b.status_led = 48;
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_CROWPANEL_21
// Elecrow CrowPanel 2.1-inch HMI; pin map from Elecrow's official Arduino demo.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 480;
  b.lcd.height = 480;
  b.lcd.round = true;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.backlight = 6;
  // Vendor sketch drives GPIO6 PWM active-high (ledcWrite 204/255 = bright).
  b.lcd.backlight_invert = false;
  b.lcd.bus.type = LcdBus::Type::Rgb;
  b.lcd.rgb.de = 40;
  b.lcd.rgb.vsync = 7;
  b.lcd.rgb.hsync = 15;
  b.lcd.rgb.pclk = 41;
  const int rgb_data[16] = {46, 3, 8, 18, 17, 14, 13, 12, 11, 10, 9, 5, 45, 48, 47, 21};
  for (int i = 0; i < 16; ++i) b.lcd.rgb.data[i] = rgb_data[i];
  b.lcd.rgb.cmd_cs = 16;
  b.lcd.rgb.cmd_sclk = 2;
  b.lcd.rgb.cmd_sda = 1;
  b.lcd.rgb.i2c_expander = 0x21;
  b.lcd.rgb.pclk_hz = 12000000;
  b.i2c = {38, 39, 400000};
  b.touch.enabled = true;
  b.touch.ppi = 229;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Cst816;  // its CST826 sends the same report
  b.touch.addr = 0x15;
  b.touch.width = 480;
  b.touch.height = 480;
  b.pwr_key.enabled = true;
  b.pwr_key.addr = 0x21;
  b.pwr_key.bit = 5;
  b.pwr_key.active_high = false;
  b.pwr_key.pcf8574 = true;  // the knob's push button is PCF8574 P5
  b.encoder = {42, 4};
  b.buttons = {-1, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Knob";
  return b;
}
#elif CONFIG_HG_BOARD_CROWPANEL_50
// Elecrow CrowPanel 5.0-inch HMI (DIS07050H). 800x480 RGB ILI6122/ILI5960 with
// GT911 capacitive touch. Pin map from Elecrow's official Arduino demo (repo
// Elecrow-RD/CrowPanel-5.0-HMI-ESP32-Display-800x480). No onboard audio.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 800;
  b.lcd.height = 480;
  b.lcd.round = false;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.backlight = 2;
  // GPIO2 drives the backlight rail; the vendor sketch writes it HIGH on boot.
  b.lcd.backlight_invert = false;
  b.lcd.bus.type = LcdBus::Type::Rgb;
  b.lcd.rgb.controller = RgbController::Ili6122;
  b.lcd.rgb.de = 40;
  b.lcd.rgb.vsync = 41;
  b.lcd.rgb.hsync = 39;
  b.lcd.rgb.pclk = 0;
  // B0..B4, G0..G5, R0..R4 in the vendor sketch's D0..D15 order.
  const int rgb_data[16] = {8, 3, 46, 9, 1, 5, 6, 7, 15, 16, 4, 45, 48, 47, 21, 14};
  for (int i = 0; i < 16; ++i) b.lcd.rgb.data[i] = rgb_data[i];
  b.lcd.rgb.swap_red_blue = false;  // blue on data[0..4] is native RGB565
  b.lcd.rgb.i2c_expander = -1;  // no PCF8574; GPIO 38 is the user GPIO_D header pin, not a panel enable
  b.lcd.rgb.pclk_hz = 15000000;
  // Scanout timings from the vendor LGFX config.
  b.lcd.rgb.timings.hsync_pulse_width = 4;
  b.lcd.rgb.timings.hsync_back_porch = 43;
  b.lcd.rgb.timings.hsync_front_porch = 8;
  b.lcd.rgb.timings.vsync_pulse_width = 4;
  b.lcd.rgb.timings.vsync_back_porch = 12;
  b.lcd.rgb.timings.vsync_front_porch = 8;
  b.lcd.rgb.timings.pclk_active_neg = true;
  b.i2c = {19, 20, 400000};
  b.touch.enabled = true;
  b.touch.ppi = 187;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Box3;  // managed GT911/TT21100 driver
  b.touch.int_gpio = -1;  // touch INT not wired; the driver polls
  b.touch.width = 800;
  b.touch.height = 480;
  b.buttons = {-1, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Screen";
  return b;
}
#elif CONFIG_HG_BOARD_CROWPANEL_P4_101
// Elecrow CrowPanel Advanced 10.1-inch ESP32-P4 V1.1.
// Hardware facts follow Elecrow V1.1 files at pinned commit 6c7c851f3105349dc24b12ad058655ba6afa98ee; no vendor code is copied. URLs are in docs/hardware.md.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.mic = {true, 24, -1, 26, true};  // PDM clock/data on I2S0
  b.speaker.enabled = true;
  b.speaker.bclk = 22;
  b.speaker.ws = 21;
  b.speaker.dout = 23;
  b.p4_speaker.enabled = true;
  b.p4_speaker.i2s_port = 1;
  b.p4_speaker.pa = 30;
  b.p4_speaker.pa_active_low = true;
  b.p4_speaker.stereo = true;
  b.p4_speaker.left_align = true;
  b.lcd.enabled = true;
  b.lcd.width = 1024;
  b.lcd.height = 600;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = false;
  b.lcd.backlight = 31;
  b.lcd.rst = -1;  // not bonded on V1.1
  b.lcd.bus.type = LcdBus::Type::Dsi;
  b.lcd.dsi.lanes = 2;
  b.lcd.dsi.lane_bit_rate_mbps = 900;
  b.lcd.dsi.dpi_clock_mhz = 51;
  b.lcd.dsi.ldo_channel = 3;
  b.lcd.dsi.ldo_voltage_mv = 2500;
  b.lcd.dsi.use_dma2d = true;
  b.i2c = {45, 46, 400000};
  b.stc8_battery = true;
  b.touch.enabled = true;
  b.touch.ppi = 118;  // estimate (see TouchConfig::ppi)
  b.touch.controller = TouchController::Gt911;
  b.touch.addr = 0x14;
  b.touch.width = 1024;
  b.touch.height = 600;
  b.touch.rst = 40;
  b.touch.int_gpio = 42;
  b.buttons = {35, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_ESP32_CYD
// ESP32-2432S028 "Cheap Yellow Display" (CYD), the revision with two USB ports
// (micro-USB and USB-C) and an ST7789 panel: a classic ESP32-WROOM-32 with 4 MB
// flash and no PSRAM, a 2.8" 240x320 panel in landscape, a resistive XPT2046
// touchscreen on its own pins, a microSD slot on VSPI and an SC8002B amplifier
// on the DAC. The panel, the BOOT key, the amplifier (through the chip's DAC) and
// a PDM microphone on the 4-pin header are wired here; touch and microSD are not
// brought up yet. The original micro-USB-only CYD has an ILI9341 and needs its
// own profile.
// Pins: witnessmenow/ESP32-Cheap-Yellow-Display (MIT), commit 0564a140, PINS.md
// and DisplayConfig/CYD2USB/User_Setup.h: the panel on HSPI with SCLK 14,
// MOSI 13, MISO 12, DC 2, CS 15, no reset, backlight GPIO 21 active-high; the
// amplifier on GPIO 26; IO22 and IO27 on the header.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 320;
  b.lcd.height = 240;
  // Landscape orientation. MADCTL 0x60 (MV|MX) rendered the UI rotated 180
  // degrees on this panel, so both mirror bits are swapped: MADCTL 0xA0
  // (MV|MY), the same landscape orientation the ST7789 T-Display-S3 uses.
  b.lcd.swap_xy = true;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = true;
  b.lcd.invert = false;    // LovyanGFX CYD_INVERT = 1
  b.lcd.bgr = false;      // LovyanGFX rgb_order = true writes MAD_RGB, i.e. native RGB565
  b.lcd.mosi = 13;
  b.lcd.miso = 12;
  b.lcd.sclk = 14;
  b.lcd.cs = 15;
  b.lcd.dc = 2;
  b.lcd.rst = -1;         // no reset line; the panel resets on power-up
  b.lcd.backlight = 21;
  b.lcd.spi_mhz = 40;
  b.speaker_dac = 26;     // SC8002B amplifier input on DAC channel 1 (GPIO26)
  // A PDM MEMS microphone on the 4-pin header: IO22 carries the PDM clock and
  // IO27 the data, so nothing else is needed (SELECT is tied to ground on the
  // module). ESP32's only PDM-to-PCM converter is on I2S0, and I2sMic picks that
  // port for a PDM mic; the board has no I2S speaker, so the port is free.
  b.mic = {true, 22, -1, 27, true};
  b.buttons = {0, -1, -1, -1};  // BOOT, the only key on the board
  b.talk_label = "BOOT";
  // A 320x240x2 = 150 KiB framebuffer does not fit: about 137 KiB of internal
  // RAM is free at boot, and it has to leave room for Wi-Fi and the audio codec
  // as well. Hold a 320x120x2 = 75 KiB band of rows instead.
  b.lcd.frame_rows = 120;
  return b;
}
#elif CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_3_4C
// Waveshare ESP32-P4-WIFI6-Touch-LCD-3.4C (SKU 31523): 800x800 round MIPI-DSI
// JD9365 panel, GT911 touch, ES8311 speaker codec + ES7210 mic ADC, C6 Wi-Fi.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  // 800x800 MIPI-DSI JD9365 panel.
  b.lcd.enabled = true;
  b.lcd.width = 800;
  b.lcd.height = 800;
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = false;
  b.lcd.round = true;
  b.lcd.backlight = 26;          // active-high PWM
  b.lcd.backlight_invert = true;
  b.lcd.rst = 27;               // LCD reset (active low)
  b.lcd.bus.type = LcdBus::Type::Dsi;
  b.lcd.dsi.controller = DsiController::Jd9365;
  b.lcd.dsi.lanes = 2;
  b.lcd.dsi.lane_bit_rate_mbps = 1500;
  b.lcd.dsi.dpi_clock_mhz = 80;
  b.lcd.dsi.ldo_channel = 3;
  b.lcd.dsi.ldo_voltage_mv = 2500;
  // CPU copies, not DMA2D: the configuration the 3.4C rev 1.3 booted and drew with (#292).
  b.lcd.dsi.use_dma2d = false;
  b.lcd.dsi.hsync_pulse_width = 20;
  b.lcd.dsi.hsync_back_porch = 20;
  b.lcd.dsi.hsync_front_porch = 40;
  b.lcd.dsi.vsync_pulse_width = 4;
  b.lcd.dsi.vsync_back_porch = 12;
  b.lcd.dsi.vsync_front_porch = 24;
  // Shared I2C bus on GPIO7/8: touch, both codecs.
  b.i2c = {7, 8, 400000};
  // Touch: GT911, reset/int not bonded.
  b.touch.enabled = true;
  b.touch.controller = TouchController::Gt911;
  b.touch.width = 800;
  b.touch.height = 800;
  b.touch.ppi = 235;  // estimate (see TouchConfig::ppi)
  b.touch.rst = -1;
  b.touch.int_gpio = -1;
  // Audio: ES8311 speaker + ES7210 mic.
  b.codec.enabled = true;
  b.codec.mclk = 13;
  b.codec.bclk = 12;
  b.codec.ws = 10;
  b.codec.dout = 9;
  b.codec.din = 11;
  b.codec.pa = 53;
  b.codec.speaker_pa = true;   // port-driven PA so we can sequence mute before amp on/off (reduces speaker pop)
  b.codec.dac_fade_ramp = true;  // the ES8311 ramps mute/unmute too
  b.codec.mic = MicCodec::Es7210;
  b.codec.speaker = SpeakerCodec::Es8311;
  b.codec.dac_mclk = true;
  b.codec.rmnm_mics = false;
  b.codec.es7210_mics = 0x03;
  // microSD slot (SDIO 3.0, 4-bit): Waveshare's XC pinout.
  b.sd = {true, 43, 44, 39, 40, 41, 42};
  // Wi-Fi via C6 over SDIO (standard P4 function board pins).
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B
// Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (SKU 32510): 1024x600 EK79007
// MIPI-DSI panel, GT911 touch, ES8311 speaker + ES7210 microphone, C6 Wi-Fi.
// Pin/timing data follows Waveshare's ESP-IDF BSP component 3.0.1.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 1024;
  b.lcd.height = 600;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = true;
  b.lcd.backlight = 32;
  b.lcd.backlight_invert = true;
  b.lcd.rst = 33;
  b.lcd.bus.type = LcdBus::Type::Dsi;
  b.lcd.dsi.controller = DsiController::Ek79007;
  b.lcd.dsi.lanes = 2;
  b.lcd.dsi.lane_bit_rate_mbps = 1000;
  b.lcd.dsi.dpi_clock_mhz = 52;
  b.lcd.dsi.ldo_channel = 3;
  b.lcd.dsi.ldo_voltage_mv = 2500;
  b.lcd.dsi.use_dma2d = true;
  b.lcd.dsi.phy_clk_auto = true;
  b.lcd.dsi.hsync_pulse_width = 10;
  b.lcd.dsi.hsync_back_porch = 160;
  b.lcd.dsi.hsync_front_porch = 160;
  b.lcd.dsi.vsync_pulse_width = 1;
  b.lcd.dsi.vsync_back_porch = 23;
  b.lcd.dsi.vsync_front_porch = 12;
  // Waveshare BSP I2C bus: SDA GPIO7, SCL GPIO8.
  b.i2c = {7, 8, 400000};
  b.touch.enabled = true;
  b.touch.controller = TouchController::Gt911;
  b.touch.width = 1024;
  b.touch.height = 600;
  // The DSI framebuffer is rotated 180° in software for this panel mounting;
  // leave the GT911 axes unmirrored so touch coordinates stay aligned to pixels.
  b.touch.mirror_x = false;
  b.touch.mirror_y = false;
  b.touch.ppi = 171;
  // Waveshare BSP leaves GT911 reset and interrupt unconnected; poll the I2C bus.
  b.codec.enabled = true;
  b.codec.mclk = 13;
  b.codec.bclk = 12;
  b.codec.ws = 10;
  b.codec.dout = 9;
  b.codec.din = 11;
  b.codec.pa = 53;
  b.codec.speaker_pa = true;
  b.codec.mic = MicCodec::Es7210;
  b.codec.speaker = SpeakerCodec::Es8311;
  b.codec.dac_mclk = true;
  b.codec.rmnm_mics = false;
  b.codec.es7210_mics = 0x03;
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "BOOT";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_WS_P4_86_PANEL
// Waveshare ESP32-P4-86-Panel (wall-box "Smart 86 Box"): 4-inch 720x720
// MIPI-DSI ST7703 panel, GT911 touch, ES8311 speaker + ES7210 mics, C6 Wi-Fi.
// Same P4 core-board wiring as the 3.4C (I2C 7/8, I2S 9-13, PA 53, SDIO 14-19,
// C6 reset 54, LCD reset 27, backlight 26 active low). Panel timing and start-up
// order follow Waveshare's ESP32-P4-WIFI6-Touch-LCD-4B BSP (same glass). Experimental.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 720;
  b.lcd.height = 720;
  // LcdConfig defaults to swap_xy/mirror_x/invert = true (SPI panels); this
  // DSI glass needs none of them (mirror_x left the picture reversed).
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.invert = false;
  b.lcd.backlight = 26;
  b.lcd.backlight_invert = true;
  b.lcd.backlight_onoff = true;  // LEDC faults on P4 v1.3 with ESP-IDF 6.1
  b.lcd.rst = 27;
  b.lcd.bus.type = LcdBus::Type::Dsi;
  b.lcd.dsi.controller = DsiController::St7703;
  b.lcd.dsi.lanes = 2;
  b.lcd.dsi.lane_bit_rate_mbps = 480;
  b.lcd.dsi.dpi_clock_mhz = 38;
  b.lcd.dsi.ldo_channel = 3;
  b.lcd.dsi.ldo_voltage_mv = 2500;
  // DMA2D copy and the automatic PHY clock source (phy_clk_src 0), as Waveshare's
  // 4B BSP and the Tab5 use on ESP-IDF 6.
  b.lcd.dsi.use_dma2d = true;
  b.lcd.dsi.phy_clk_auto = true;
  b.lcd.dsi.hsync_pulse_width = 20;
  b.lcd.dsi.hsync_back_porch = 50;
  b.lcd.dsi.hsync_front_porch = 50;
  b.lcd.dsi.vsync_pulse_width = 4;
  b.lcd.dsi.vsync_back_porch = 20;
  b.lcd.dsi.vsync_front_porch = 20;
  b.i2c = {7, 8, 400000};
  b.touch.enabled = true;
  b.touch.controller = TouchController::Gt911;
  b.touch.width = 720;
  b.touch.height = 720;
  b.touch.ppi = 254;  // 720x720 on a 4-inch diagonal
  b.touch.rst = -1;
  b.touch.int_gpio = -1;
  b.codec.enabled = true;
  b.codec.mclk = 13;
  b.codec.bclk = 12;
  b.codec.ws = 10;
  b.codec.dout = 9;
  b.codec.din = 11;
  b.codec.pa = 53;
  b.codec.speaker_pa = true;
  b.codec.dac_fade_ramp = true;
  b.codec.mic = MicCodec::Es7210;
  b.codec.speaker = SpeakerCodec::Es8311;
  b.codec.dac_mclk = true;
  // All four ES7210 channels as R M N M (as on the 1.85C), so one microphone can be picked.
  // Measured against a Tab5 with the same pink noise from a PC speaker: both front mics
  // are 6-11 dB short at 2-4 kHz and about 9 dB heavy at 250-500 Hz (the enclosure),
  // and averaging them deepens the dip. The mic in slot 3 plus two peaking EQs brings
  // every band from 125 Hz to 11 kHz within 2.5 dB of the Tab5.
  b.codec.stereo32 = true;
  b.codec.rmnm_mics = true;
  b.codec.es7210_mics = 0x0f;
  b.codec.rmnm_slot = 3;
  b.codec.mic_gain_db = 30.0f;
  {
    // At 24 kHz: -10 dB at 300 Hz (Q 1), +10 dB at 3 kHz (Q 1).
    static const hg::Biquad kP4_86MicEq[] = {
        {0.95540995f, -1.86381303f, 0.91416636f, -1.86381303f, 0.86957631f},
        {1.35860251f, -1.17967359f, 0.30970788f, -1.17967359f, 0.66831039f},
    };
    b.codec.mic_eq = kP4_86MicEq;
    b.codec.mic_eq_stages = 2;
  }
  // No user key on the front: hold the screen to talk, swipe down to cancel.
  b.buttons = {-1, -1, -1, -1};
  b.talk_label = "Hold screen";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_M5STACK_TAB5
// M5Stack Tab5 (ESP32-P4 + ESP32-C6), 2026 revision with the ST7121 glass:
// 720x1280 MIPI-DSI, ST7123-family touch at 0x55, ES8388 speaker + ES7210 mics,
// two PI4IOE5V6416 expanders (port_tab5.cpp). Pins and timing follow M5Stack's
// own BSP in M5Tab5-UserDemo (components/m5stack_tab5). Experimental: run on
// one unit (docs/hardware-validation.md#m5stack-tab5-partial-physical-report).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.tab5 = true;
  b.lcd.enabled = true;
  b.lcd.width = 720;
  b.lcd.height = 1280;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  b.lcd.backlight = 22;  // active high
  b.lcd.backlight_onoff = true;  // LEDC faults on this P4 v1.3 with ESP-IDF 6.1
  b.lcd.rst = -1;        // expander 0x43 P4, released by tab5_begin()
  b.lcd.bus.type = LcdBus::Type::Dsi;
  b.lcd.dsi.controller = DsiController::St7121;
  b.lcd.dsi.lanes = 2;
  b.lcd.dsi.lane_bit_rate_mbps = 965;
  b.lcd.dsi.dpi_clock_mhz = 70;
  b.lcd.dsi.ldo_channel = 3;
  b.lcd.dsi.ldo_voltage_mv = 2500;
  b.lcd.dsi.use_dma2d = true;
  b.lcd.dsi.phy_clk_auto = true;
  b.lcd.dsi.hsync_pulse_width = 2;
  b.lcd.dsi.hsync_back_porch = 40;
  b.lcd.dsi.hsync_front_porch = 40;
  b.lcd.dsi.vsync_pulse_width = 20;
  b.lcd.dsi.vsync_back_porch = 24;
  b.lcd.dsi.vsync_front_porch = 200;
  // Internal I2C0: expanders, touch, codecs, BMI270, RX8130.
  b.i2c = {31, 32, 400000};
  b.touch.enabled = true;
  b.touch.controller = TouchController::St7123;
  b.touch.addr = 0x55;
  b.touch.width = 720;
  b.touch.height = 1280;
  b.touch.ppi = 294;  // 5.0" 720x1280
  b.codec.enabled = true;
  b.codec.mclk = 30;
  b.codec.bclk = 27;
  b.codec.ws = 29;
  b.codec.dout = 26;  // to the ES8388
  b.codec.din = 28;   // from the ES7210
  b.codec.pa = -1;    // expander 0x43 P1, switched through CodecSpeaker::board_pa
  b.codec.speaker = SpeakerCodec::Es8388;
  b.codec.mic = MicCodec::Es7210;
  b.codec.dac_mclk = true;
  b.codec.rmnm_mics = false;
  b.codec.es7210_mics = 0x03;  // MIC1 | MIC2, the front pair
  b.codec.es7210_probe_last = 0x42;  // expander 0x43 answers on the same bus
  // The BMI270 at 0x68 stays off until its axes are checked on a board: a wrong
  // mapping would put the screen to sleep face up.
  b.rtc = {true, 0x32, RtcChip::Rx8130};
  // microSD on SDMMC slot 0 (LDO channel 4 powers its I/O).
  b.sd = {true, 43, 44, 39, 40, 41, 42};
  // No user GPIO key on the front: hold the screen to talk, swipe down to cancel.
  b.buttons = {-1, -1, -1, -1};
  b.talk_label = "Hold screen";
  b.cancel_label = "Swipe down";
  return b;
}
#elif CONFIG_HG_BOARD_CARDPUTER_ADV || CONFIG_HG_BOARD_CARDPUTER_V11
// M5Stack K132-Adv and K132-V11 / Stamp-S3A. Hardware facts and pinned vendor references:
// See the two Cardputer sections in docs/hardware.md. No external PSRAM on ESP32-S3FN8.
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 135;
  b.lcd.swap_xy = true;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = false;
  b.lcd.gap_x = 40;
  b.lcd.gap_y = 53;
  b.lcd.mosi = 35;
  b.lcd.sclk = 36;
  b.lcd.cs = 37;
  b.lcd.dc = 34;
  b.lcd.rst = 33;
  b.lcd.backlight = 38;
#if CONFIG_HG_BOARD_CARDPUTER_V11
  b.lcd.frame_rows = 32;  // save 49,440 bytes for audio and TLS without PSRAM
  // No I2C codec. GPIOs 8 and 9 are keyboard outputs on this revision.
  b.mic = {true, 43, -1, 46, true, true};  // SPM1423, right slot
  b.speaker = {true, 41, 43, 42};
#else
  b.i2c = {8, 9, 400000};
  b.codec.enabled = true;
  b.codec.mclk = -1;  // ES8311 derives its clock from BCLK
  b.codec.bclk = 41;
  b.codec.ws = 43;
  b.codec.dout = 42;
  b.codec.din = 46;
  b.codec.dac_mclk = false;
  b.codec.mic = MicCodec::Es8311;
  b.codec.amp_supply_v = 3.3f;
#endif
  b.latch_power.enabled = true;
  b.latch_power.adc = 10;
  b.latch_power.mv_ratio = 2;
  b.latch_power.power_off_supported = false;  // mechanical switch
  b.buttons = {0, -1, -1, -1};
  b.talk_label = "G0";
  b.cancel_label = "Fn+Esc";
  return b;
}
#elif CONFIG_HG_BOARD_CUSTOM
// Kconfig leaves a disabled bool undefined, so map each one explicitly.
#ifdef CONFIG_HG_LCD_SWAP_XY
constexpr bool kSwapXY = true;
#else
constexpr bool kSwapXY = false;
#endif
#ifdef CONFIG_HG_LCD_MIRROR_X
constexpr bool kMirrorX = true;
#else
constexpr bool kMirrorX = false;
#endif
#ifdef CONFIG_HG_LCD_MIRROR_Y
constexpr bool kMirrorY = true;
#else
constexpr bool kMirrorY = false;
#endif
#ifdef CONFIG_HG_LCD_INVERT
constexpr bool kInvert = true;
#else
constexpr bool kInvert = false;
#endif

BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
#if CONFIG_HG_LCD_ENABLED
  b.lcd.enabled = true;
  b.lcd.width = CONFIG_HG_LCD_WIDTH;
  b.lcd.height = CONFIG_HG_LCD_HEIGHT;
  b.lcd.swap_xy = kSwapXY;
  b.lcd.mirror_x = kMirrorX;
  b.lcd.mirror_y = kMirrorY;
  b.lcd.invert = kInvert;
  b.lcd.gap_x = CONFIG_HG_LCD_GAP_X;
  b.lcd.gap_y = CONFIG_HG_LCD_GAP_Y;
  b.lcd.spi_mhz = CONFIG_HG_LCD_SPI_MHZ;
#endif
  b.lcd.mosi = CONFIG_HG_LCD_PIN_MOSI;
  b.lcd.sclk = CONFIG_HG_LCD_PIN_SCLK;
  b.lcd.cs = CONFIG_HG_LCD_PIN_CS;
  b.lcd.dc = CONFIG_HG_LCD_PIN_DC;
  b.lcd.rst = CONFIG_HG_LCD_PIN_RST;
  b.lcd.backlight = CONFIG_HG_LCD_PIN_BL;
#if CONFIG_HG_MIC_ENABLED
  b.mic = {true, CONFIG_HG_MIC_PIN_SCK, CONFIG_HG_MIC_PIN_WS, CONFIG_HG_MIC_PIN_SD};
#endif
#if CONFIG_HG_SPK_ENABLED
  b.speaker = {true, CONFIG_HG_SPK_PIN_BCLK, CONFIG_HG_SPK_PIN_WS, CONFIG_HG_SPK_PIN_DOUT};
#endif
  b.buttons = {CONFIG_HG_BTN_TALK, CONFIG_HG_BTN_CANCEL, CONFIG_HG_BTN_UP, CONFIG_HG_BTN_DOWN};
  b.status_led = CONFIG_HG_STATUS_LED;
  return b;
}
#elif CONFIG_HG_BOARD_AI_PASSPORT
// FoloToy AI Passport: an ESP32-C3 with 8 MB flash and no PSRAM. A 2.4" 240x320
// ST7789P3 on SPI2 at 80 MHz, an ES8311 codec on I2S0 with its amplifier always
// enabled, and three keys (up, down, ok) sharing GPIO0 through a resistor
// ladder. A 500 mAh cell sits behind a CW2017 fuel gauge on the codec's I2C bus.
// Pins: FoloToy/ai-passport components/bsp/include/bsp_pins.h (MIT).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.width = 240;
  b.lcd.height = 320;
  // Portrait, the way the glass is mounted: no axis swap, no mirroring.
  b.lcd.swap_xy = false;
  b.lcd.mirror_x = false;
  b.lcd.mirror_y = false;
  // The factory firmware sends INVON unconditionally (bsp_pins.h:26).
  b.lcd.invert = true;
  b.lcd.mosi = 9;
  b.lcd.sclk = 8;
  b.lcd.cs = 1;
  b.lcd.dc = 20;
  b.lcd.rst = -1;         // not wired to the MCU: esp_lcd falls back to a software reset
  b.lcd.backlight = 21;   // active-high, LEDC PWM
  b.lcd.spi_mhz = 80;
  // No PSRAM: the full 240x320x2 = 150 KiB frame does not fit. Hold a
  // 240x60x2 = 28 KiB band and let the UI draw the screen in bands of that size.
  b.lcd.frame_rows = 60;
  // ES8311 and the CW2017 fuel gauge share I2C0.
  b.i2c = {10, 7, 400000};
  b.codec.enabled = true;
  b.codec.mclk = 6;
  b.codec.bclk = 5;
  b.codec.ws = 3;
  b.codec.dout = 2;
  b.codec.din = 4;
  b.codec.pa = -1;                    // the amplifier's enable is not wired: always on
  b.codec.speaker = SpeakerCodec::Es8311;
  b.codec.mic = MicCodec::Es8311;     // the codec's own ADC takes the analog microphone
  b.codec.dac_addr = 0x18;
  // FoloToy's BSP opens the ES8311's ADC with 30 dB of analog gain
  // (bsp_audio.c:467); the codec default of 24 dB would record quietly.
  b.codec.mic_gain_db = 30.0f;
  // Three keys on one ADC pin (bsp_pins.h:40-81): up 0 mV, down ~300 mV, ok
  // ~595 mV, released ~3300 mV.
  b.buttons_adc.enabled = true;
  b.buttons_adc.gpio = 0;
  b.buttons_adc.count = 3;
  b.buttons_adc.windows[0] = {0, 150, ButtonRole::Up};
  b.buttons_adc.windows[1] = {150, 447, ButtonRole::Down};
  b.buttons_adc.windows[2] = {447, 1900, ButtonRole::Talk};  // the ok key
  // No cancel key on the board: holding ok is cancel.
  b.buttons_adc.cancel_long_press = 2;
  b.buttons_adc.cancel_long_press_ms = 800;
  // That leaves hold-to-talk unusable — a sentence lasts longer than the 800 ms
  // cancel press, so releasing would drop it. Tap starts the device in tap mode:
  // one tap records, a second tap sends, and holding ok still cancels.
  b.talk_mode_default = "tap";
  b.cw2017 = true;
  b.talk_label = "OK";
  b.cancel_label = "HOLD";
  return b;
}
#elif CONFIG_HG_BOARD_OPENGND_S1
// OpenGND S1 (SKU-01): ESP32-S3-WROOM-1U-N16R8 (16 MB flash, 8 MB octal PSRAM),
// 2.8" 320x240 NV3031A IPS over SPI, Hynitron CST226SE capacitive touch (0x5A),
// ES8311 mono DAC + NS4150B PA (GPIO 45) + ES7210 dual-mic ADC on shared I2C/I2S,
// top quadrature rotary dial with push (GPIO 14/47/21), back key SW3 (GPIO 48),
// power/settings key SW4 (GPIO 18), and IO7 soft-power battery latch (GPIO 7)
// with 4:1 VBAT ADC (GPIO 5) and TP4056 CHRG_STAT (GPIO 6).
// Pinout follows github.com/OpenGND/s1-firmware at a9048f31 (Apache-2.0, see NOTICE).
BoardConfig make() {
  BoardConfig b{};
  b.name = kBoardName;
  b.lcd.enabled = true;
  b.lcd.controller = LcdController::Nv3031a;
  b.lcd.width = 320;
  b.lcd.height = 240;
  b.lcd.swap_xy = true;
  b.lcd.mirror_x = true;
  b.lcd.mirror_y = false;
  b.lcd.invert = false;
  b.lcd.mosi = 13;
  b.lcd.sclk = 10;
  b.lcd.cs = 12;
  b.lcd.dc = 11;
  b.lcd.rst = 9;
  b.lcd.backlight = 8;
  b.lcd.spi_mhz = 40;
  b.i2c = {/*sda*/ 2, /*scl*/ 1, 100000};
  b.codec.enabled = true;
  b.codec.mclk = 42;
  b.codec.bclk = 40;
  b.codec.ws = 39;
  b.codec.dout = 41;
  b.codec.din = 38;
  b.codec.pa = 45;
  b.codec.amp_supply_v = 3.3f;
  b.codec.mic_gain_db = 24.0f;
  b.codec.speaker = SpeakerCodec::Es8311;
  b.codec.mic = MicCodec::Es7210;
  b.codec.es7210_mics = 0x03;  // MIC1 + MIC2; MIC3 is playback reference
  b.touch.enabled = true;
  b.touch.controller = TouchController::Cst226;
  b.touch.addr = 0x5A;
  b.touch.rst = -1;  // shared with LCD RST (GPIO 9), already pulsed by SpiDisplay
  b.touch.int_gpio = 46;
  b.touch.width = 240;
  b.touch.height = 320;
  b.touch.mirror_x = true;
  b.touch.mirror_y = false;
  b.touch.swap_xy = true;
  b.touch.ppi = 143;  // 320x240 across a 2.8 inch diagonal
  b.buttons.talk = 14;    // rotary knob push
  b.buttons.cancel = 48;  // SW3 back key
  b.encoder.a = 47;
  b.encoder.b = 21;
  b.encoder.steps_per_detent = 4;
  b.latch_power.enabled = true;
  b.latch_power.adc = 5;       // ADC1_CH4, 4:1 VBAT divider
  b.latch_power.enable = -1;   // IO7 RTC-held latch managed by port_opengnd_s1.cpp
  b.latch_power.charging = 6;  // TP4056-MS CHRG_STAT (active low)
  b.latch_power.mv_ratio = 4;
  b.latch_power.max_battery_mv = 4500;
  b.latch_power.power_off_supported = true;
  b.latch_power.charging_active_high = false;
  b.latch_power.usb_external_power = true;
  b.latch_power.key = 18;      // SW4 short press: screen sleep/wake; 2.5 s hold powers off (ognd_pwr_sup also enforces 4 s / SW4+SW3 2 s fallback)
  b.talk_label = "KNOB";
  b.cancel_label = "BACK";
  return b;
}
#else
#error "Select a board in menuconfig (Hermes Gadget -> Board)"
#endif

}  // namespace

const BoardConfig& board_config() {
  static const BoardConfig config = make();
  return config;
}

int lcd_power_pin(const BoardConfig& b) {
  // The T-Display-S3's panel rail is gated by GPIO 15. It reuses the battery
  // latch's enable pin, so report it from there rather than from the LCD config.
#if CONFIG_HG_BOARD_T_DISPLAY_S3
  return b.latch_power.enable;
#else
  (void)b;
  return -1;
#endif
}

const char* board_tag() { return kBoardTag; }

}  // namespace hgp
