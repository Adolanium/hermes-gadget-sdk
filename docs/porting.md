# Porting: new boards, displays, audio, inputs, sensors and actions

The core (`firmware/core`) never changes for a new board. A port is drivers plus configuration.

## Add a board with existing drivers

The common case is an SPI ST7789 panel, an I2S microphone, an I2S amplifier and GPIO buttons.

1. Add a Kconfig choice in `firmware/esp32/main/Kconfig.projbuild`:

   ```kconfig
   config HG_BOARD_MY_BOARD
       bool "My Board (ST7789 240x240, ICS-43434, MAX98357A)"
   ```

2. Return its description from `firmware/esp32/main/board.cpp`:

   ```cpp
   #elif CONFIG_HG_BOARD_MY_BOARD
   BoardConfig make() {
     BoardConfig b{};
     b.name = "my-board";
     b.lcd = {true, 240, 240, /*swap_xy*/ false, false, false, /*invert*/ true, 0, 0,
              /*mosi*/ 23, /*sclk*/ 18, /*cs*/ 5, /*dc*/ 16, /*rst*/ 17, /*bl*/ 4, 40};
     b.mic = {true, 26, 25, 33};
     b.speaker = {true, 27, 14, 12};
     b.buttons = {0, 35, -1, -1};
     return b;
   }
   ```

3. Add `firmware/esp32/boards/my-board/sdkconfig.defaults` with the target, flash size, PSRAM mode, and `CONFIG_HG_BOARD_MY_BOARD=y`. Where it picks another option of a choice the base file sets, such as the flash size, also turn the base option off (`# CONFIG_ESPTOOLPY_FLASHSIZE_4MB is not set`); the build checks that every line took effect ([build checks](development.md#build-checks)). Add a PlatformIO env if you use it; every env is part of the next release. A board with PSRAM also copies the network-buffer lines from another PSRAM board's file ([network buffers](#network-buffers)).
4. Add `firmware/esp32/boards/my-board/board.json` with the name and one-line description the browser installer shows: `{"title": "...", "summary": "...", "docs": "docs/hardware.md#my-board"}`. Add `"ready_made": true` for an all-in-one board with nothing to wire; the installer then shows a "Nothing to wire" badge, so the summary needn't say it.

5. Add a simulator profile with the same screen size and peripherals to `BOARDS` in `python/hermes_gadget/sim/runner.py`, so UI work happens on the desktop.

6. Document the wiring in [hardware.md](hardware.md).

Complete the [board contribution checklist](../CONTRIBUTING.md#adding-a-board), including CI, the supported-hardware comparison, and verification status. Before flashing, use **Custom pins** in menuconfig to try a wiring without writing code.

## Check a hardware driver

- Confirm pin functions against the manufacturer's schematic for the exact board revision. Guard absent pins before GPIO access or bit shifts. Record voltage-divider ratios and signal polarity explicitly.
- Expose only capabilities the circuit supports. A panel power rail does not imply device shutdown, and a battery ADC does not establish charging state or battery percentage.
- Check timing against the configured FreeRTOS tick rate. `pdMS_TO_TICKS(3)` is zero at 100 Hz; use a delay that guarantees the hardware's minimum interval. Exercise immediate sleep/wake and repeated brightness changes, not only a normal boot.
- Use the APIs from this project's ESP-IDF version. Build the affected profile locally. For a shared code change, add the `full-ci` label so CI builds every board, as [development](development.md#test-suites) describes.
- Pin the manufacturer's source revision for initialization sequences and drivers. Follow the [licensing requirements](../CONTRIBUTING.md#licensing), including source notices and distribution packages.
- Record physical results with the [hardware checklist](hardware-validation.md#record-a-physical-test). If hardware is unavailable or testing is incomplete, state that limitation and retain experimental status.

## A different display

Five display configurations ship: `SpiDisplay` supports ST7789 and ILI9342 variants over SPI, and the ST77916 and SPD2010 over QSPI; `ParallelDisplay` supports the ST7789 over an 8-bit I80 parallel bus; `AmoledDisplay` supports CO5300 over QSPI, including round AMOLED modules; `DsiDisplay` supports the CrowPanel P4 EK79007 panel over MIPI-DSI, and an ST7123 through `esp_lcd_st7123` 1.0.2. No board selects the ST7123. Its init commands are that component's defaults. The P4 audio path is a board-specific adapter; the shared Gadget audio and power APIs remain unchanged. For a round panel set `round` in the board config: the UI then keeps to the square inside the circle. BOX-3 uses the managed TT21100/GT911 touch drivers. Its LCD and touch share one reset line, so initialize the display before touch. CoreS3 uses FT5x06 for touch and keeps the known LCD hints from touch firmware IDs 0x10/0x12. For other IDs it requires a direct LCD register signature, read over 3-wire SPI on MOSI before the hardware SPI bus starts; no response leaves the display unavailable. Where the LCD and touch resets are TCA9554 expander outputs, set `expander_reset.mask` to those outputs; the other expander bits keep their values. An ST77916 panel gets Waveshare's 1.85C tables, chosen by the panel ID the driver reads, unless the board names its own with `lcd.st77916_panel` (the ESP-VoCat's table is in `panel_vocat.hpp`). Supplies switched straight from a GPIO, such as the ESP-VoCat's LCD/SD rail (GPIO 9, on when low) and codec supply (GPIO 48, on when high), go in `power_rails` with the level that turns each on; the firmware sets them before any peripheral starts and waits `power_rails_settle_ms`. A rail behind a high-side switch whose gate follows the pin's average, such as the ESP-Mosaico's VCC_PW (GPIO 60, on when low), sets `ramp_ms`: the firmware then sweeps the pin's PWM duty from off to on over that time, so the inrush current stays bounded, and holds it on as a plain GPIO afterwards. The same glass mounted another way round on another board keeps its CO5300 table and sets `amoled.madctl` to the MADCTL value it needs.

`ParallelDisplay` is the T-Display-S3 reference. It holds the panel’s active-low RD input, GPIO9, high, configures an 8-bit bus with `esp_lcd_new_i80_bus()`, creates its I80 panel IO with `esp_lcd_new_panel_io_i80()`, and attaches the ST7789 using `esp_lcd_new_panel_st7789()`. Panel reset, initialization, inversion, axis swap, mirroring, address gap and display enable use the `esp_lcd_panel_*` operations; the board-specific ST7789 power/gamma registers are sent through `esp_lcd_panel_io_tx_param()`. Frame rows are transferred through the I80 panel IO in DMA-capable chunks. The T-Display-S3 backlight uses an AW9364 one-wire pulse-counter protocol on its backlight GPIO, not LEDC PWM: drive low for 3 ms to turn it off; drive high to wake/enable it, then send clock pulses to select one of 16 brightness steps. The port maps requested brightness to those steps.

Implement `hg::Display` (`firmware/core/include/hg/hal.hpp`):

| Method | What it must do |
|---|---|
| `info()` | Width, height, whether to store pixels byte-swapped (most SPI panels want big-endian RGB565, so return `swap_bytes = true`), whether a backlight can be dimmed, and whether the panel is `round` |
| `framebuffer()` | An RGB565 buffer you own (PSRAM on ESP32). It holds the whole panel, or a band of rows when `framebuffer_rows()` says so |
| `flush(y0, y1)` | Push full-width rows `[y0, y1)` to the panel |
| `set_backlight(percent)` | Optional |
| `framebuffer_rows()` | Optional. Rows the framebuffer holds, or `0` (the default) when it holds the whole panel. Return a band on a board that cannot spare a whole-panel buffer: the UI then draws each changed band once per window (see below) |
| `set_frame_origin(y)` | Optional. Maps the framebuffer onto panel rows `[y, y + framebuffer_rows())` for later draws and flushes. Only means something with a banded `framebuffer_rows()` |
| `take_redraw_request()` | Optional. `true` once when a lost transfer left the panel stale and the buffer holds no rows to resend; the UI answers by redrawing the whole screen |

A **banded framebuffer** is how a board with no PSRAM fits: the port owns only `width × framebuffer_rows()` pixels and reports the row count from `framebuffer_rows()`. The UI then renders each changed band once per window it spans, moving the window with `set_frame_origin()` between draws, so no drawing code needs to know about the banding. `SpiDisplay` on the CYD (`firmware/esp32/main/port_display.cpp`) is the reference: it reserves a 320×120 band in an early constructor, before the heap fragments, and keeps `take_redraw_request()` set after a flush times out, until a repaint reaches the panel, because the band holds no rows to resend. An image overlay (`image.start`) is composed in the framebuffer over several packets, so a banded display leaves `display.image` out of its hello and refuses an image sent anyway.

`SpiDisplay` in `port_display.cpp` is the reference. It drives ST7789, ILI9341/ILI9342, ST77916 (QSPI), SPD2010 (QSPI) and GC9A01 panels; set `b.lcd.controller`. An SPD2010 panel uses Espressif's driver in SPI mode 3. That driver refuses axis swap, and the width drawn, including any x gap, must be a multiple of 4. The Waveshare ESP32-S3-Touch-LCD-1.46 selects this controller. Its touch part is the same SPD2010 on I2C, through Espressif's `esp_lcd_touch_spd2010` 2.1.0. A GC9A01 whose glass wants different gate timing or supply levels gets a `Gc9a01Panel` entry with those register changes, sent after the driver's default bring-up (`panel_spotpear128.hpp` is the example). To add another panel, swap `esp_lcd_new_panel_st7789` for the matching `esp_lcd` driver (most are managed components). For RGB/parallel or QSPI AMOLED panels, the same interface applies with that panel's `esp_lcd` IO.

`SpiDisplay` sends rows through one DMA staging buffer with `hg::BandFlush` (`firmware/drivers/band_flush.hpp`). It never refills the buffer while a transfer may still read it, and a transfer that does not finish pauses the screen without blocking the app. A new panel that stages rows for DMA can use it the same way.

For an active-low GPIO backlight driven by `SpiDisplay`, set `b.lcd.backlight_invert = true` in the board's `make()`. The default is `false` for active-high backlights. LEDC inverts the output so brightness still ranges from 0 percent off to 100 percent on. This flag is separate from `b.lcd.invert`, which controls pixel colors, and does not apply to board-specific backlight callbacks or the T-Display-S3's AW9364 driver. Verify off, intermediate brightness, full brightness, and screen-timeout wake on the physical board.

**Round panels** (for example a 1.75" 466×466 AMOLED): set `round = true`. The UI then draws inside the square inscribed in the circle, keeps everything else dark, centres the status row, and tells the host `"shape": "round"`. Try it with the `sim-466x466-round` simulator board.

- **Monochrome or e-paper:** convert RGB565 to your format in `flush()`. The UI uses dark backgrounds with light text and accents, so thresholding the luminance works.
- **Very small screens** (128×64): the layout scales text to 1×. You may want a slimmer layout; `Ui` reads only `DisplayInfo`.

## Network buffers

lwIP's default TCP window and send buffer are 5,760 bytes. One connection can't move more than that per round trip, so on a link with a long round trip, such as a phone hotspot (120 to 175 ms), the gadget's WebSocket tops out between about 33 and 48 KB/s. Microphone audio at 24 kHz needs 48 KB/s, so the device drops recording frames (`hg: recording: N of M audio frames not sent`). Replies sent as Opus need only about 3 KB/s and aren't affected, and neither are recordings from a build with `CONFIG_HG_MIC_OPUS`.

Every board with PSRAM therefore sets, in its `sdkconfig.defaults`:

```text
CONFIG_LWIP_TCP_WND_DEFAULT=32768
CONFIG_LWIP_TCP_SND_BUF_DEFAULT=32768
CONFIG_LWIP_TCP_RECVMBOX_SIZE=32
CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y
```

The last line puts the Wi-Fi and lwIP buffers in PSRAM, so the larger windows don't take internal RAM, which the audio path and the radio need. When a module turns out to have no PSRAM (most profiles set `CONFIG_SPIRAM_IGNORE_NOTFOUND`), they fall back to internal RAM. A board without PSRAM keeps the defaults.

## Recording buffer

A board with PSRAM sets `DeviceProfile::recording_alloc` to a PSRAM allocator (`main.cpp` does when `esp_psram_is_initialized()`). The app then keeps each recording whole while it uploads, so a slow link delays audio instead of dropping it and a connection lost mid-recording loses nothing ([the recording buffer](architecture.md#the-recording-buffer)). It takes 2 MB at 16 kHz or 3 MB at 24 kHz at start-up, for the 60 s limit. Have it return null unless about 1 MB of PSRAM stays free afterwards (`RecordingBuffer::leaves_headroom`), as `main.cpp` does: faces, WebSocket send copies and event payloads prefer PSRAM and would otherwise fall back to internal RAM. When it returns null, the app streams without the buffer, as on a board without PSRAM: a connection lost mid-recording then ends the recording. Leave it unset without PSRAM.

## Battery and power

Set `Hal::power` only after the board's power driver starts successfully. `Power::read()` returns current readings or `nullopt` on a failed read. Each measurement is optional; omit a percentage when the hardware has no fuel gauge. `power_off()` requests a local shutdown and reports whether the request succeeded. The settings menu asks for a second selection before calling it.

The AXP2101's fuel gauge can read well off on a given cell. A board can set `BoardConfig::battery_curve` and `battery_charge_curve` to curves measured on its own cell (`firmware/drivers/battery_curve.hpp`, with the AMOLED-1.75C's as the example): the driver then reports the percentage from the voltage on those curves instead of the gauge.

While the screen is off, nothing is happening and `Power::external_power()` reports battery power, the app calls `System::set_dozing(true)`, and `set_dozing(false)` before it draws again. The ESP32 port lets the chip light-sleep then only on boards that set `BoardConfig::light_sleep` (for example, the AMOLED-1.75C). Such a board also needs `CONFIG_PM_ENABLE` and `CONFIG_FREERTOS_USE_TICKLESS_IDLE` in its `sdkconfig.defaults`, and its panel, touch-reset, amplifier and I2C pins must hold their level through sleep: `keep_pins_through_sleep()` in `main.cpp` does that for the AMOLED panel's pins and any `power_rails`. On a light-sleep board, a touch controller whose report expires before the next doze poll needs `TouchConfig::int_wakes` with `CONFIG_PM_LIGHT_SLEEP_CALLBACKS`: while dozing, its INT becomes a low-level light-sleep wake source, and a sleep exit hook sends the touch task to read it. The `touch_wake` setting off leaves INT quiet for the doze. While a lock still holds the chip awake in a doze (a Wi-Fi join attempt calls `EspSystem::set_sleep_held`), INT stays on its edge interrupt, since there is no light sleep to wake from.

The Bluetooth-enabled AMOLED-2.06 keeps light sleep disabled. Its FT3168 uses the normal edge interrupt on GPIO 38 for screen-off taps when touch wake is enabled.

Wi-Fi power save follows the same state on every ESP32 board (`firmware/drivers/wifi_power.hpp`, applied in `port_wifi.cpp`). Plugged in, on a board that can't tell, or during a turn, it is off (`WIFI_PS_NONE`), so reply audio doesn't arrive in bursts. On battery it is `WIFI_PS_MIN_MODEM`. While `App::dozing()` and `App::traffic_at()`, the last message from Hermes other than its heartbeat ping, is at least 10 s old, it is `WIFI_PS_MAX_MODEM`, with the listen interval of 3 beacons that `Wifi::configure` asks for when joining. The screen lighting, a turn, or another message goes back to minimum at once, and the `wifi_deep_sleep` setting off (`App::wifi_deep_sleep()`) never goes past it. Each switch logs `hg.wifi: power save: off|min modem|max modem`.

A board with PSRAM can reach Hermes over a Tailscale tailnet ([tailnet.md](tailnet.md)): `BoardConfig::tailnet` plus the sdkconfig lines in [hardware verification](hardware-validation.md#tailnet). Off on every board until a report. The port then sets `DeviceProfile::tailnet`, which adds the `tailnet` and `ts_key` settings, and calls `App::on_tunnel(up, detail)` as its tunnel to the Hermes host comes and goes: with `tailnet on` the app connects only while it is up, and shows `detail` while it waits. `port_tailnet.cpp` is the ESP32 reference, with its decisions in `firmware/drivers/tailnet_watch.hpp`.

The AXP2101 implementation is in `firmware/drivers/axp2101.cpp`, with the ESP32 I2C connection in `port_power.cpp`. It leaves charger settings and supply rails unchanged. The core reports unavailable sensor values as JSON `null` to replace earlier readings at the gateway.

CoreS3 has a separate `CoreS3Control` in `firmware/drivers/cores3.cpp`. It enables the required audio supplies, boost and AW9523 reset outputs before display, touch and audio initialization. Its masked writes preserve unrelated settings. `SpiDisplay::board_backlight` routes brightness through DLDO1 on this board. Native tests cover supply values, reset timing, preservation of other registers, brightness and failed I2C access. The LCD probe also rejects a reported GPIO level/direction error, attempting to deselect the panel and restore SDA to output before returning. GPIO tests check software ordering, not electrical timing or a physical E panel. `CodecAudioConfig::speaker` selects the AW88298 driver for CoreS3; other profiles keep ES8311.

A display that advertises `has_backlight` must accept zero percent to turn dark. An OLED or AMOLED driver sets `emissive`, so the UI draws its background true black and leaves those pixels unlit. `screen_timeout` dims and then darkens an idle display while keeping the device connected. Raw touch drivers should use `TouchGestures`, which consumes the first touch when waking. Button input through `App::on_button` does the same.

## Display frame sync

An SPI panel wired to the controller's tearing-effect output can set `LcdConfig::te_gpio`. The core calls `Display::begin_frame()` before each UI render; the first flush after it waits for one rising TE edge (active-high V-blank pulse) for up to 30 ms. Frames without changed rows send nothing and wait for nothing. A panel still scans while its GRAM is written, so a transfer longer than one refresh can span a frame boundary; this aligns the start of updates.

## Motion

Boards with an accelerometer can offer face-down sleep. Set `DeviceProfile::motion_sensor` when the sensor starts, and call `App::on_motion(x_mg, y_mg, z_mg)` from the app task 5-25 times a second with lightly smoothed milli-g values in the device frame: `+x` towards the right of the picture, `+y` towards its top, `+z` out of the screen towards the viewer. A board lying flat with the screen up reads about `(0, 0, +1000)`. Samples older than two seconds are ignored, so a stalled sensor cannot keep the screen dark.

`firmware/drivers/qmi8658.cpp` with `port_motion.cpp` is the QMI8658 reference: a 10 Hz task reads the chip on its own device handle on the shared I2C bus, and the app loop polls it and forwards only new samples. Fill in `BoardConfig::imu` (`ImuConfig`): the I2C address, which chip axis feeds each device axis (`x_from` and friends), and its sign. Add the `imu` entry only after `diag` confirms the axes on a real board: lying face down, `motion.z` reads near `-1000`; lying screen up, near `+1000`; standing with the picture's top edge up, `motion.y` near `+1000`. The `face_down_sleep` setting turns the sleep on; it is off by default. On a board that can sleep face down, the console's `status` includes `"face_down": true|false`.

A 10 Hz motion task wakes a light-sleeping chip every 100 ms. A slower poll while dozing must stay under the core's two-second stale limit, or the screen lights.

## Clock

Boards with a display can offer the resting clock ([using-gadget.md](using-gadget.md#resting-clock)). Implement `System::wall_time(WallTime&)` (`hal.hpp`) to return the local time; it returns false until the port knows the time, and the clock face stays off until then. On the ESP32 port, `port_time.cpp` is the reference: a board declares its clock chip with `BoardConfig::rtc` (`RtcConfig`, I2C address), and at boot the port probes the PCF85063 on the shared bus and seeds the system clock from its UTC time — a chip that does not answer, one whose backup power was lost, or one that holds an impossible time (a digit past 9, a day past the month's end) is skipped and the port waits for the network instead. While the `clock` setting is above 0 and the network is up, SNTP (`pool.ntp.org`) runs, and each sync writes the time back to the chip. The `timezone` extra setting is a POSIX TZ string applied through `TZ` and `tzset()`; a string newlib cannot read means UTC.

## Audio through a codec chip

Boards like the ESP32-S3-BOX family and the ESP32-S3-Touch-AMOLED-1.75 route audio through codecs (ES7210 or ES7243E ADC, ES8311 DAC) configured over I2C. `CodecAudio`, `CodecMic` and `CodecSpeaker` in `port_codec.cpp` implement `hg::AudioIn` and `hg::AudioOut` on top of `esp_codec_dev` for that pair: fill in `BoardConfig::codec` and `BoardConfig::i2c`. `SpeakerCodec::Es8388` selects the ES8388 speaker driver in that same component. No board selects the ES8388 yet. Other codecs follow the same contracts:

- **`AudioIn`:**
  - `start(rate)` begins capture.
  - Deliver mono PCM16 chunks of about 20 ms with `App::on_mic_samples` through the event queue (`EventType::Mic`). Never call `App` from a driver task.
  - `stop()` ends capture.
- **`AudioOut`:**
  - `begin(rate)` opens a stream.
  - `write()` must not block: buffer about 1.5 s; the server keeps 0.5 s of lead.
  - `buffer_bytes()` returns how many bytes of mono PCM16 that buffer holds (0, the default, for unknown). The hello announces it as `caps.speaker.buffer_ms`, and the server then sends up to half of it ahead (at most 3 s), so a bigger buffer rides out a jittery link. Report what was actually allocated, not the size asked for.
  - `end()` drains the buffer.
  - `abort()` drops it immediately.
  - `busy()` stays true until the buffered audio has played out, and no longer once a closed stream has nothing left to play.
  - Audio written right after `begin()` must survive the previous stream's `abort()`: a port whose task empties its queue later waits for that in `begin()`, as `I2sSpeaker` does.

`I2sMic` and `I2sSpeaker` in `port_audio.cpp` are the reference implementations. The device declares its rates in `DeviceProfile`, and the server resamples to the speaker rate, so a 24 kHz or 48 kHz codec works without host changes.

## Inputs

`App::on_button(Button, pressed)` takes four logical buttons: `Talk`, `Cancel`, `Up`, `Down`. Map any physical input onto them:

- **Touch screen:** `hg::TouchGestures` (`firmware/core/include/hg/touch.hpp`) turns raw touch samples into the buttons: hold anywhere is `Talk`, a quick tap answers "yes", a swipe down is `Cancel`, and a sideways swipe opens the profile grid. On a [choice](protocol.md#choices) a tap picks the answer under it, and a list longer than the screen scrolls with the finger. Feed it from the touch driver and set `DeviceProfile::touch_screen` so the hints say "Hold the screen to talk". `port_touch.cpp` does this for a CST9217. A touch controller wired to its own I2C pins sets `BoardConfig::touch.bus`; the firmware then opens that bus on the second I2C controller, as the Spotpear muma and 1.28-BOX do. Set `touch.ppi` to the glass's pixels per inch (resolution over the nominal diagonal, or the diameter of a round panel) so tap targets such as the profile grid cells come out about 7 mm tall; without it the UI assumes 200.
- **A keyboard:** ESC → `Cancel`, the arrow keys → `Up` / `Down`, Enter → `Talk`. Its users read ESC as "back": set `DeviceProfile::cancel_back`, and `Cancel` in the settings ends a running check or leaves the menu instead of stepping to the next item (the hint bar says "ESC: back").
- **Rotary encoder:** detents → `Up` / `Down`; push → `Talk`.
- **A single button:** `Talk` only. Long-press handling for `Cancel` belongs in the port.

Set `DeviceProfile::has_cancel_button`, `has_scroll_buttons` and the labels so the hint bar and the `hello` capabilities match the hardware. Where a long press of the CANCEL key belongs to something else, such as a Linux launcher that ends the app while ESC is held, set `DeviceProfile::cancel_hold = false`: holding CANCEL then starts no new session (and leaves no interpreter mode), and the port offers `new-session` another way, for example a key chord that runs the console command. A board with `has_scroll_buttons` and no touchscreen works the profile grid with UP, DOWN and TALK, so with colour faces it also sets aside the grid's [thumbnails](protocol.md#profile-thumbnails) from `colour_face_alloc`, as a touchscreen does.

A board whose only `Talk` key is also its Cancel when held (the AI Passport's ok key) reports most presses at once: at rest a press starts the recording, and the hold then cancels it with a whole `Cancel` tap (pressed, then released) followed by `Talk, false`. Only a press that nothing could take back is withheld: `app.talk_press_irreversible()` is true while a tap-mode recording is open, which the press would send, or a question is on screen, which it would answer. For such a press:

- Send nothing when the key goes down, and call `app.hold_end_of_speech(true)`: it freezes the silence detector, so a pause neither ends the utterance (which in tap mode sends it) nor counts as the silence that gives up on one.
- When the key is released before the hold threshold, call `app.hold_end_of_speech(false)` and send `Talk, true` then `Talk, false`: the tap sends the recording or answers the question.
- When the hold threshold passes first, call `app.hold_end_of_speech(false)` and send the `Cancel` tap alone, with no `Talk` events: it discards the recording, answers a yes/no question "no" or cancels a choice, as CANCEL does on every board and as the screen says.
- In both cases send nothing if `app.talk_press_irreversible()` has turned false in the meantime (the recording ended on its own limit, or the question expired), or if `app.question_takes_press(held_ms)` is false: `on_button()` judges a press by the moment it is called, and a key that went down before the question was armed was meant for something else.

`port_buttons.cpp` does this for the AI Passport, and the cases named "one key for TALK and CANCEL" in `firmware/tests/test_app.cpp` run the same calls against the core.

## Sensors

Call `app.set_sensor("co2_ppm", value)` whenever you have a reading; the core rate-limits reporting. The agent sees the latest values (with their age) through `gadget_devices`. Sensor names are free-form; include the unit (`temperature_c`, `humidity_pct`).

For events worth an agent reaction ("doorbell pressed", "motion"), use `app.emit_event(name, data, /*notify_agent=*/true)`. It arrives in Hermes as a message from the device.

## Device actions (agent → hardware)

An action is a named capability with a JSON-Schema parameter object and a description written for the model. Register it before `app.begin()`:

```cpp
hg::Action relay;
relay.name = "relay.set";
relay.description = "Switch the desk lamp relay on or off.";
hg::json::parse(R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"]})",
                relay.params);
relay.handler = [](const hg::json::Value& args, hg::json::Value& result, std::string& error) {
  if (!args["on"].is_bool()) { error = "on must be true or false"; return false; }
  gpio_set_level(GPIO_NUM_21, args["on"].as_bool());
  result.set("on", args["on"].as_bool());
  return true;
};
app.add_action(std::move(relay));
```

The device declares its actions in `hello`. Hermes's model discovers them through the per-device context and `gadget_devices`, and calls them with `gadget_action`. No Hermes or plugin change is needed. Handlers run on the app task: keep them short, and post long work to another task and report completion with an event.

The firmware ships `speaker.volume` and `screen.brightness` when the hardware allows, and `screen.language` on every board with a display. The simulator adds `led.set` and `buzzer.beep` as examples.

The firmware also ships `timer.start`, `timer.status` and `timer.cancel` on every board with a display or a speaker. The alarm beeps only where the board has a speaker. See [timers](using-gadget.md#timers) for what the device shows.

Every board with a display also ships [`face.set`](protocol.md#the-faceset-action), which gives the face an expression. It needs nothing from the port.

For runnable Linux examples, see [Home Assistant and MQTT](home-automation.md). They expose fixed lamp targets, report temperature availability and return a job ID for work that completes asynchronously.

## A non-ESP32 device

Anything that can run C++17 can host the core: a Raspberry Pi with a small display, a Zephyr board, a Linux handheld. Implement the six HAL interfaces and an event loop that calls `App::tick()`. The simulator's `firmware/sim/src/hgsim.cpp` is the smallest complete port. A complete one for a Linux handheld, with framebuffer, PipeWire audio, a keyboard and a camera, is the [M5Stack CardputerZero app](https://github.com/GottZ/hermes-gadget-cardputerzero), kept in its own repository ([supported hardware](supported-hardware.md#ports-in-other-repositories)). Devices that cannot run the core can speak [the protocol](protocol.md) directly.

For updates over Hermes, give the core an `hg::Updater` (`firmware/core/include/hg/hal.hpp`). The device then advertises `caps.ota`, and `hermes gadget update` streams it an image, which the core authorizes and hands to the `Updater` unread. Package the update as an [HGIMG1 image](protocol.md#update-images), a 108-byte header with the version and the board in front of the payload:

```bash
hermes-gadget pack-update build/my-gadget --version 0.2.0 --board my-board --out my-gadget-0.2.0.bin
hermes gadget update "Desk" my-gadget-0.2.0.bin
```

`--board` is the name the device sends in its `hello`; the plugin refuses the image for a device that reports another board. The `Updater` gets the whole file, header included, so `capacity()` must hold the header too. Have it check the magic and the board before it installs the payload, as the ESP32 port checks its own images, and keep the running version until the new one reaches Hermes (`pending_verify()` and `confirm()`).
