// Board description: which peripherals exist and how they are wired.
//
// Select the board's pins and drivers in board.cpp through the Kconfig choice.
// Board-specific power/reset sequencing runs before peripheral initialization.
// See docs/porting.md for the display, audio, input and power contracts.
#pragma once

#include <cstdint>

#include "battery_curve.hpp"
#include "mic_eq.hpp"

namespace hgp {

// How a parallel panel is wired. An I80 panel uses eight data lines and a write
// strobe here; an RGB panel is wired in LcdConfig::rgb.
struct LcdBus {
  enum class Type : uint8_t { Spi, I80, Rgb, Dsi };
  Type type = Type::Spi;
  int data[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
  int wr = -1;
  int pclk_mhz = 16;
};

// A 16-bit RGB panel scanned continuously. The ST7701 needs 3-wire SPI
// commands and a PCF8574 reset/power sequence; the ILI6122 and ST7262 need
// only the RGB scanout.
enum class RgbController { St7701, Ili6122, St7262 };

// RGB scanout timings. Each CrowPanel's datasheet differs, so the values live
// in the board config rather than being hardcoded in the driver.
struct RgbTimings {
  uint16_t hsync_pulse_width = 4, hsync_back_porch = 20, hsync_front_porch = 10;
  uint16_t vsync_pulse_width = 4, vsync_back_porch = 20, vsync_front_porch = 10;
  bool hsync_idle_low = false, vsync_idle_low = false;  // vendor polarity: false = idle high
  bool de_idle_high = false;
  bool pclk_active_neg = false;
  bool pclk_idle_high = false;
};

struct RgbPanelConfig {
  int de = -1, vsync = -1, hsync = -1, pclk = -1;
  int data[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  int cmd_cs = -1, cmd_sclk = -1, cmd_sda = -1;  // 3-wire SPI command bus (ST7701)
  int i2c_expander = -1;  // PCF8574 address; -1 when no expander is fitted
  // True when data[0..4] carry red (the 2.1's wiring), so flush() swaps red and
  // blue; false when they carry blue, which is esp_lcd's native RGB565.
  bool swap_red_blue = true;
  uint32_t pclk_hz = 12000000;
  RgbController controller = RgbController::St7701;
  RgbTimings timings{};   // panel scanout timings (per-datasheet)
  // Rows in each of the two internal-RAM buffers an interrupt refills from the PSRAM
  // framebuffer. 0: DMA reads the PSRAM directly. Use 0 where the PSRAM keeps up and the
  // chip isn't an ESP32-S3: only there does ESP-IDF resynchronise after a late refill, so
  // elsewhere each one leaves the picture this many rows out of place for good.
  uint8_t bounce_rows = 20;
};

// MIPI-DSI panel controller. Only meaningful when bus.type == Type::Dsi.
// St7123 uses Espressif esp_lcd_st7123 1.0.2 and that component's default init.
// St7121 uses esp_lcd_st7121 1.0.1 and its default init (M5Stack Tab5, 2026 glass).
enum class DsiController { Ek79007, Jd9365, St7123, St7121, St7703 };

// A MIPI-DSI panel: a serial bus on dedicated SoC pins (no GPIO numbers), a
// PHY that needs its own internal LDO rail, and a DPI clock. The CrowPanel and
// Waveshare P4 boards use this.
struct DsiPanelConfig {
  DsiController controller = DsiController::Ek79007;  // DSI panel controller
  int lanes = 2;                  // DSI data lanes
  int lane_bit_rate_mbps = 900;   // per-lane bit rate
  int dpi_clock_mhz = 51;         // pixel clock
  int ldo_channel = 3;            // internal LDO channel powering the DSI PHY
  int ldo_voltage_mv = 2500;      // that channel's voltage
  bool use_dma2d = true;          // DMA2D-assisted flush, falling back to a CPU copy
  // Let ESP-IDF choose the DSI PHY clock source for the chip revision instead of
  // MIPI_DSI_PHY_CLK_SRC_DEFAULT (needed on the 7B's P4 rev 3.x).
  bool phy_clk_auto = false;
  // Video timing; the P4's EK79007 panel's porches are wide.
  int hsync_pulse_width = 70, hsync_back_porch = 160, hsync_front_porch = 160;
  int vsync_pulse_width = 10, vsync_back_porch = 23, vsync_front_porch = 12;
};

enum class LcdController { St7789, Box3, CoreS3, St77916, Gc9a01, Sh8601, Ili9341, Spd2010, Nv3031a };

// Which vendor initialization table an ST77916 panel gets. Waveshare's 1.85C
// tables are chosen by the panel ID the driver reads; the ESP-VoCat's glass
// takes Espressif's own table (panel_vocat.hpp).
enum class St77916Panel { Waveshare185, Vocat };

// Register changes a GC9A01 panel gets after Espressif's default bring-up.
// Glass from different makers wants different gate timing and supply levels;
// None keeps the driver's defaults.
enum class Gc9a01Panel { None, SpotpearBox128 };

struct LcdConfig {
  bool enabled = false;
  uint16_t width = 320, height = 240;  // after rotation
  bool swap_xy = true, mirror_x = true, mirror_y = false, invert = true;
  int gap_x = 0, gap_y = 0;
  int mosi = -1, sclk = -1, cs = -1, dc = -1, rst = -1, backlight = -1;
  int spi_mhz = 40;
  LcdBus bus{};
  RgbPanelConfig rgb{};
  DsiPanelConfig dsi{};  // used when bus.type == LcdBus::Type::Dsi
  LcdController controller = LcdController::St7789;
  St77916Panel st77916_panel = St77916Panel::Waveshare185;
  Gc9a01Panel gc9a01_panel = Gc9a01Panel::None;
  bool reset_active_high = false;
  bool backlight_invert = false;  // active-low GPIO backlight, independent of pixel inversion
  bool bgr = false;  // the panel's color filter is BGR (SpiDisplay)
  int d1 = -1, d2 = -1, d3 = -1;  // QSPI data0 uses mosi
  bool round = false;
  uint8_t font_scale = 1;  // UI text scale multiplier, clamped so the scale stays 1..4 (hg::DisplayInfo)
  uint16_t mascot_px = 0;   // largest mascot bitmap; 0 keeps the largest that fits
  // SPI data-in (the CYD wires its panel's SDO to GPIO 12); -1 when unused.
  // Last, so positional initializers written before it existed keep their meaning.
  int miso = -1;
  // SpiDisplay's SPI mode; -1 picks the controller's (3 for the SPD2010, else 0).
  // After miso for the same reason.
  int8_t spi_mode = -1;
  // Rows a board with no PSRAM keeps in its framebuffer (0 = the whole panel).
  // The port reserves that band from an early constructor and the UI draws the
  // screen in bands of that size (Display::framebuffer_rows).
  uint16_t frame_rows = 0;
  // Drive the backlight pin as a plain on/off GPIO instead of LEDC PWM (DsiDisplay).
  // ESP-IDF 6.1's LEDC driver faults writing the gamma RAM on an ESP32-P4 v1.3
  // (Store access fault in ledc_hal_clear_left_off_fade_param, M5Stack Tab5).
  bool backlight_onoff = false;
};

struct I2sMicConfig {
  bool enabled = false;
  int sck = -1, ws = -1, sd = -1;
  bool pdm = false;  // PDM mic: sck carries the PDM clock, sd the data; ws unused
  // Last, so positional initializers written before it existed keep their meaning.
  // MEMS mics (INMP441, MSM261) put a 24-bit sample in one 32-bit slot.
  // L/R tied high selects the right slot. Left stays the default.
  bool right = false;
};

struct I2sSpeakerConfig {
  bool enabled = false;
  int bclk = -1, ws = -1, dout = -1;
  // Send each 16-bit sample in a 32-bit slot, so BCLK is 64 x fs instead of 32 x fs. A
  // PCM510x without MCLK makes its clock from BCLK, and at 16 kHz supports only 64 x fs.
  bool slot32 = false;
};

// P4-only speaker controls; the pin tuple remains in I2sSpeakerConfig.
struct P4SpeakerConfig {
  bool enabled = false;
  int i2s_port = 1;
  int pa = -1;
  bool pa_active_low = false;
  bool stereo = false;
  bool left_align = false;
};

// Which vendor bring-up table a CO5300 panel needs. The round 466x466 1.75"
// modules write extra page-2 registers. The 1.32" round module uses the same
// 466 window with the short table and a 100 ms sleep-out. The 1.43C round
// module uses that short table with a column offset of 8 and MADCTL 0xC0.
// The rectangular 368x448 1.8" module, the 410x502 2.06" watch and the
// 480x480 2.16" board use the shorter tables from Waveshare's board support
// packages.
enum class AmoledPanel { Co5300_466, Co5300_368, Co5300_410, Co5300_480, Co5300_132, Co5300_143c };

// QSPI AMOLED with a CO5300 controller (round 466x466, rectangular 368x448 or 410x502).
struct AmoledConfig {
  bool enabled = false;
  uint16_t width = 466, height = 466;
  int cs = -1, sclk = -1, d0 = -1, d1 = -1, d2 = -1, d3 = -1, rst = -1;
  int gap_x = 0, gap_y = 0;  // the controller's RAM is wider than the glass
  int qspi_mhz = 40;
  bool round = false;
  uint8_t corner_inset = 0;  // extra top-bar padding for rounded corners (hg::DisplayInfo)
  AmoledPanel panel = AmoledPanel::Co5300_466;
  // Replaces the table's MADCTL (0x36) value when 0-255: the same glass mounted another
  // way round on another board. -1 keeps the table's value.
  int madctl = -1;
};

struct I2cBusConfig {
  int sda = -1, scl = -1;
  uint32_t hz = 400000;
};

// Speaker and microphone codecs sharing one duplex I2S bus, controlled over
// I2C. ES8311 and ES8389 can use one handle for both directions; ES8388 is
// speaker-only here.
enum class SpeakerCodec { Es8311, Aw88298, Es8388, Es8389 };

// Separate microphone ADCs, or the speaker codec's own analog microphone ADC.
enum class MicCodec { Es7210, Es7243e, Es8311, Es8389 };

struct CodecAudioConfig {
  bool enabled = false;
  int mclk = -1, bclk = -1, ws = -1, dout = -1, din = -1;
  int pa = -1;               // speaker amplifier enable, active high
  float amp_supply_v = 5.0f;  // amplifier supply; the ES8311 driver sets its output level from it
  float amp_reserve_db = 0;   // ES8389 only: how far below full scale 100% volume stays, for an amplifier that clips
  float mic_gain_db = 24.0f;
  uint32_t vad_end_silence_ms = 900;  // tap mode's end-of-speech pause (DeviceProfile::vad_end_silence_ms)
  float vad_min_rms = 500.0f;  // tap mode's speech floor for this mic (DeviceProfile::vad_min_rms)
  bool drop_silent_recordings = false;  // vad_min_rms was measured here: hold mode drops recordings without speech
  SpeakerCodec speaker = SpeakerCodec::Es8311;
  MicCodec mic = MicCodec::Es7210;
  bool stereo32 = false;      // two 32-bit I2S slots per frame instead of one 16-bit slot
  bool rmnm_mics = false;     // the ES7210 sends four 16-bit channels R M N M; average the M slots (ws185.hpp)
  // With rmnm_mics: 1 or 3 records only the microphone in that slot; 0 averages both.
  uint8_t rmnm_slot = 0;
  // A fixed correction for the enclosure (hg::MicEq), applied to the mono capture.
  const hg::Biquad* mic_eq = nullptr;
  uint8_t mic_eq_stages = 0;
  bool speaker_pa = false;    // CodecSpeaker drives `pa`, not esp_codec_dev (see CodecAudio::begin)
  bool dac_fade_ramp = false; // ES8311 speaker only: its DAC ramps volume on mute/unmute (reg 0x37)
  bool dac_mclk = true;       // false: ES8311/ES8389 derive their clock from BCLK
  // The speaker codec's 7-bit I2C address when its address pin moves it off the driver's
  // default (an ES8311 at 0x19 instead of 0x18). 0 keeps the default.
  uint8_t dac_addr = 0;
  uint8_t es7210_mics = 0x03;  // ES7210_SEL_MIC1 | ES7210_SEL_MIC2
  // Last 7-bit address the ES7210 probe tries (AD1/AD0 strap 0x40-0x43). Lower where
  // another device on the bus answers in 0x40-0x43, as the Tab5's expander does at 0x43.
  uint8_t es7210_probe_last = 0x43;
  // ES7243E 7-bit I2C address when MicCodec::Es7243e (CodecAudio::begin shifts it to the
  // 8-bit form esp_codec_dev takes). An older ES7243 at 0x13 is used instead when it answers
  // and this address doesn't.
  uint8_t mic_addr = 0x10;
  // Read the microphone from the right I2S slot instead of the left (mono 16-bit only).
  bool mic_right_slot = false;
  // Both directions share clocks. The ES8389 without MCLK runs at 48 kHz on the
  // Waveshare S31 (its driver has no BCLK setting for the other boards' 24 kHz).
  uint32_t sample_rate = 24000;
};

// Capacitive touch on the I2C bus: hold to talk, tap, swipe down to cancel.
// St7123: the ST7123/ST7121 panels' built-in touch at 0x55 (M5Stack Tab5).
enum class TouchController { Cst9217, Box3, Ft5x06, Cst816, Gt911, Spd2010, Axs5106, St7123, Cst226 };

struct TouchConfig {
  bool enabled = false;
  uint8_t addr = 0x5A;
  int rst = -1;
  int int_gpio = -1;  // touch INT line; -1 when not wired (driver polls instead)
  // INT low wakes the chip from light sleep while dozing (FT5x06 with INT only): for a
  // controller whose report expires before the next doze poll would read it.
  bool int_wakes = false;
  uint16_t width = 0, height = 0;
  bool mirror_x = false, mirror_y = false;
  bool swap_xy = false;  // CST9217 report: exchange x and y after mirroring (esp_lcd_touch order)
  int16_t offset_y = 0;  // subtracted from y when the UI starts below the panel's first row
  // Pixels per inch of the glass, so touch targets come out about 7 mm tall (hg::DeviceProfile::touch_ppi).
  // Estimates from the panel's nominal diagonal (diameter if round) and resolution, not measurements.
  uint16_t ppi = 0;
  TouchController controller = TouchController::Cst9217;
  // The touch controller's own I2C bus; unset = the board's shared bus. When set,
  // an expander key (pwr_key) is read on this bus too, unless pwr_key names its own.
  I2cBusConfig bus{};
  // Touch INT wired to the pwr_key expander instead of a GPIO: its bit in input port 0,
  // active low; -1 when not. The touch controller is then read only while INT is low.
  // An SPD2010 polled between reports answers "no points", which reads as a lift.
  int8_t int_expander_bit = -1;
};

// An accelerometer on the I2C bus (face-down sleep). The port maps its
// axes into the device frame: +x towards the right of the picture, +y towards
// its top, +z out of the screen towards the viewer. `*_from` picks the sensor
// axis feeding a device axis (0 = x, 1 = y, 2 = z), `*_sign` its direction.
enum class ImuChip { Qmi8658, Bmi270 };

struct ImuConfig {
  bool enabled = false;
  uint8_t addr = 0x6B;
  int8_t x_from = 0, y_from = 1, z_from = 2;
  int8_t x_sign = 1, y_sign = 1, z_sign = 1;
  ImuChip chip = ImuChip::Qmi8658;
};

// An RTC on the I2C bus, keeping UTC across power loss.
enum class RtcChip { Pcf85063, Rx8130 };

struct RtcConfig {
  bool enabled = false;
  uint8_t addr = 0x51;
  RtcChip chip = RtcChip::Pcf85063;
};

// A key whose level is read from a TCA9554 or PCF8574 I/O expander input (e.g.
// a PMIC's power key). Acts as CANCEL: a press cancels, holding 2 s starts a
// new session.
struct ExpanderKeyConfig {
  bool enabled = false;
  uint8_t addr = 0x20;
  uint8_t bit = 0;
  bool active_high = true;
  bool pcf8574 = false;  // a PCF8574 has no registers: read its port directly
  // The expander's own I2C bus when it isn't the touch controller's (TouchConfig::bus).
  // Register 0 is read either way: a PCA9535's input port 0 sits there too, so `bit`
  // 0-7 covers its P0 pins.
  I2cBusConfig bus{};
};

// Reset lines on a TCA9554 I/O expander, pulsed before the display and touch
// start. Only the bits in `mask` change.
struct ExpanderResetConfig {
  uint8_t addr = 0x20;
  uint8_t mask = 0;  // 0 = no expander resets
  uint16_t hold_ms = 10, settle_ms = 50;  // low pulse, then the wait before the display starts
};

// TCA9554 or PCA9535 outputs that stay owned after boot. `low` is driven low and held
// (an active-low enable). `reset` is pulsed low, then left high. `backlight`
// starts high and follows screen brightness as on or off. `addr` 0 probes
// 0x38 (TCA9554A, A2=A1=A0=0) and then 0x20 (TCA9554).
//
// A PCA9535 (16 bits, P0 in the low byte) also takes `startup_high`: supply
// switches driven high at boot. Its bits are set before the app brings up
// Wi-Fi, so a `power_hold` among them latches the supply while the power key
// is still held. Driving `power_hold` low again powers the board off.
// `startup_high` and `power_hold` are ignored on a TCA9554.
struct ExpanderLevelConfig {
  bool enabled = false;
  uint8_t addr = 0;
  bool pca9535 = false;
  uint16_t low = 0, reset = 0, backlight = 0;
  uint16_t startup_high = 0;
  uint16_t hold_ms = 10, settle_ms = 20;
  uint16_t power_hold = 0;
};

// A supply switch driven straight from a GPIO, set once at boot before any
// peripheral starts and then left alone (the ESP-VoCat's LCD/SD rail and codec
// supply).
struct PowerRail {
  int gpio = -1;          // -1 = unused
  bool on_level = true;   // the level that turns the rail on
  // Soft start: sweep the pin's PWM duty from off to on over this many ms, so a
  // high-side switch whose gate follows the average opens gradually and the inrush
  // current stays bounded. 0 switches the pin straight on.
  uint16_t ramp_ms = 0;
};

struct ButtonConfig {
  int talk = -1, cancel = -1, up = -1, down = -1;  // active-low GPIOs, -1 = absent
};

// What a key does, for boards whose keys aren't one GPIO each.
enum class ButtonRole : uint8_t { Talk, Cancel, Up, Down };

// Several keys on one ADC pin: each key pulls the node down to its own voltage
// through a resistor ladder, so only one can be read at a time. Polled with the
// same cadence as ButtonConfig::GPIO keys (port_buttons.cpp).
struct AdcButtonConfig {
  bool enabled = false;
  int gpio = -1;  // an ADC1 pin; -1 = absent
  // Voltage windows in millivolts, as measured on the board. A reading above
  // every window is the released state, so keep the top window well clear of it.
  struct Window {
    uint16_t min_mv = 0, max_mv = 0;
    ButtonRole role = ButtonRole::Talk;
  };
  Window windows[4]{};
  uint8_t count = 0;
  // Holding this window's key is the CANCEL key on a board that has none: the
  // app gets Talk released, then Cancel pressed, and Cancel released on lift.
  int8_t cancel_long_press = -1;  // index into windows, -1 = none
  uint16_t cancel_long_press_ms = 800;

  constexpr bool has_role(ButtonRole role) const {
    for (uint8_t i = 0; i < count; ++i) {
      if (windows[i].role == role) return true;
    }
    return false;
  }
};

// A quadrature rotary encoder on two GPIOs. Each detent is an Up or Down press.
struct EncoderConfig {
  int a = -1, b = -1;  // -1 = absent
  // Mouse-wheel style encoder: one low pulse per detent on exactly one channel,
  // and the channel picks the direction. False = classic quadrature.
  bool pulse_per_detent = false;
  // Quadrature steps from one detent to the next: 4 when the wheel rests only at A=B=1,
  // 2 when it rests at both A=B=1 and A=B=0 (the SenseCAP Watcher's wheel).
  uint8_t steps_per_detent = 4;
};

// A battery behind a resistive divider, with a latch that keeps it powered.
struct LatchPowerConfig {
  bool enabled = false;
  int adc = -1, enable = -1, charging = -1;  // adc -1: no battery voltage reading
  int backlight = -1;
  // VBAT = VADC * ratio. Waveshare's LCD-1.54 divides by three; the T-Display-S3
  // divides by two. Ignored when the ADC pin is -1.
  int mv_ratio = 3;
  uint16_t max_battery_mv = 4998;
  bool power_off_supported = true;
  // The charging signal's level while charging. Most chargers pull it low; the
  // Spotpear muma and 1.28" box drive it high.
  bool charging_active_high = false;
  // Report external power from the charging signal or a USB host on the S3's own
  // USB port, so battery-only savings (Wi-Fi modem sleep) can apply. A charger
  // without data that has finished charging then counts as battery.
  bool usb_external_power = false;
  // A power key on a GPIO, active low: a short press turns the screen off and on,
  // holding it for hg::PowerKey::kHoldMs releases the latch (power off on battery).
  int key = -1;
};

// A microSD slot wired for 4-bit SDIO (port_sdlog.cpp mirrors the device log
// to /sdcard/hermes.log). Pins are -1 when the board has no slot.
struct SdConfig {
  bool enabled = false;
  int clk = -1, cmd = -1, d0 = -1, d1 = -1, d2 = -1, d3 = -1;
};

struct BoardConfig {
  const char* name;
  LcdConfig lcd;
  I2sMicConfig mic;
  I2sSpeakerConfig speaker;
  P4SpeakerConfig p4_speaker;
  ButtonConfig buttons;
  AdcButtonConfig buttons_adc;  // keys on one ADC pin, when the board has them
  EncoderConfig encoder;
  AmoledConfig amoled;
  I2cBusConfig i2c;
  CodecAudioConfig codec;
  TouchConfig touch;
  ImuConfig imu;
  RtcConfig rtc;
  ExpanderKeyConfig pwr_key;
  ExpanderResetConfig expander_reset;
  ExpanderLevelConfig expander_levels;
  PowerRail power_rails[2];
  uint16_t power_rails_settle_ms = 0;  // wait after switching the rails on
  bool axp2101 = false;
  bool cw2017 = false;  // an I2C fuel gauge on the shared bus (the AI Passport)
  bool bq27220 = false;  // TI fuel gauge at 0x55 on the shared bus, powered by the cell
  bool stc8_battery = false;  // CrowPanel P4 STC8 companion on the shared I2C0 bus
  bool axp_audio_supply = false;
  bool axp_power_key = false;  // PWR reaches only the AXP2101: read its short press there
  // Light sleep while dozing (hg::System::set_dozing): on battery with the screen
  // off and nothing happening. Needs CONFIG_FREERTOS_USE_TICKLESS_IDLE.
  bool light_sleep = false;
  // The battery's measured discharge and charge curves (drivers/battery_curve.hpp).
  hg::Curve battery_curve, battery_charge_curve;
  bool cores3 = false;
  bool sticks3 = false;  // the M5PM1 switches the LCD rail and the speaker amplifier
  bool stopwatch = false;  // M5IOE1 supplies/resets/amplifier and the M5PM1 (StopWatchBoard)
  // M5Stack Tab5: two PI4IOE5V6416 expanders power the C6, release the LCD reset and
  // switch the speaker amplifier (port_tab5.cpp). Brought up before Wi-Fi.
  bool tab5 = false;
  // A phone companion app over Bluetooth LE (port_ble.cpp). Experimental: needs
  // the Bluetooth lines in the board's sdkconfig.defaults and stays off until the
  // board passes the checks in docs/hardware-validation.md#bluetooth.
  bool bluetooth = false;
  // Reaching Hermes over a Tailscale tailnet (port_tailnet.cpp, docs/tailnet.md).
  // Experimental: needs the tailnet lines in the board's sdkconfig.defaults (PSRAM
  // boards only) and stays off until the board passes the checks in
  // docs/hardware-validation.md#tailnet.
  bool tailnet = false;
  LatchPowerConfig latch_power;
  SdConfig sd;  // a microSD slot wired for logging (port_sdlog.cpp)
  int status_led = -1;
  // A speaker driven by the chip's own DAC, with no I2S and no codec: the pin the
  // board's amplifier input hangs off (25 = DAC channel 0, 26 = DAC channel 1),
  // e.g. the CYD's SC8002B on GPIO26. It plays the boot beeps (port_dac.cpp); the
  // gadget's replies are not routed there yet.
  int speaker_dac = -1;
  const char* talk_label = "TALK";
  const char* cancel_label = "CANCEL";
  // How the TALK key records until the user says otherwise: "hold" (release sends)
  // or "tap" (a second press sends). A board whose only Cancel gesture is a long
  // press on TALK cannot use "hold" — every utterance longer than that press is
  // cancelled — so it starts in "tap" instead.
  const char* talk_mode_default = "hold";
};

// GPIO held high to power the panel's peripheral rail. Boards without one
// leave it -1; the driver must see it high before it initialises the panel.
int lcd_power_pin(const BoardConfig& b);

const BoardConfig& board_config();
// "HGBOARD=<board name>", the tag every image carries.
const char* board_tag();

}  // namespace hgp
