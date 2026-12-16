# Porting: new boards, displays, audio, inputs, sensors and actions

The core (`firmware/core`) never changes for a new board. A port is drivers plus configuration.

## Use ESP Board Manager

The 37 ESP32 release profiles use ESP Board Manager 0.7.6 and ESP-IDF 6.1. BMGR discovers the `esp_boards`, `m5stack_boards` and `esp_friends_boards` packs and the local YAML packages in `firmware/esp32/components/boards/`. It applies hardware overrides from `components/board_overlays/<bmgr_board>/board_amend.yaml` automatically. Release profiles under `firmware/esp32/boards/` supply the installer metadata, OTA identity and application defaults. [Package schema](../firmware/esp32/components/boards/README.md)

### Build a profile

Activate ESP-IDF 6.1 and run these commands from the repository root. Use the
`BMGR_BOARD` value in `firmware/esp32/boards/<profile>/bmgr.env`. Run
`idf.py bmgr -l` from `firmware/esp32` to list available board names.

```bash
cd firmware/esp32
idf.py bmgr -b esp32_s3_box_3
idf.py build
```

The image is `build/hermes_gadget.bin`. To install it over USB, run
`idf.py -p /dev/ttyACM0 flash monitor` with the port for your board.

ESP-IDF reads the base `sdkconfig.defaults`, the generated
`board_manager.defaults` and the matching Hermes profile's
`sdkconfig.defaults` in that order. Boards without a Hermes profile, such as
`esp32_s3_lcd_ev_board`, use the first two layers and the BMGR board name
as their OTA identity.

Run `idf.py bmgr -b <bmgr_board>` again after editing board YAML or an overlay.
When switching boards, move the previous `sdkconfig` aside and run
`idf.py fullclean` before selecting the new board.

### CI and release builds

From `firmware/esp32`, run `python3 tools/build_board.py <profile>` for CI,
release validation or separate output directories for multiple boards. Pass
the profile directory name. The helper generates the board and builds into
`build/<profile>/`, then verifies the OTA size, board identity and matching ELF.
Move any root `sdkconfig` aside before running the helper. BMGR writes shared
files under `components/gen_bmgr_codes/`, so use separate checkouts for concurrent
board builds. [Build checks](development.md#build-checks)

### Device names

Hermes prepares the board and opens the devices it uses by name. BMGR owns their handles and initializes declared dependencies. Optional cameras and SD cards are opened on demand.

| Device or record | What Hermes uses |
|---|---|
| `display_lcd` | RGB565 over DSI, RGB, RGB with 3-wire SPI, SPI, QSPI or I80. Use `CONFIG_HG_DISPLAY_FRAME_ROWS` for a banded framebuffer on boards without PSRAM. |
| `lcd_brightness`, `lcd_backlight` | Optional PWM, GPIO or custom backlight. Some AMOLED panels set brightness through the panel interface. |
| `lcd_touch` | Touch controller and its coordinate transforms, optionally on a dedicated I²C bus. |
| `btn_talk`, `btn_cancel`, `btn_up`, `btn_down`, `btn_pwr` | Named GPIO buttons. Talk falls back to `button_key1`, `boot_button`, `ai_button` or `function1_button`. Cancel also accepts `button_key2`. |
| `audio_dac`, `audio_adc` | Audio codecs, including boards whose single ES8311 handles both streams. Raw I²S uses `i2s_audio_in` or `i2s_mic` for capture and `i2s_audio_out` or `i2s_spk` for playback. |

## Add a board with existing drivers

For new wiring, add a package under `components/boards/`. For a managed board, put hardware deltas in the matching directory under `components/board_overlays/` and list the fragments and source files in its `board_amend.yaml`.

1. Add the single line `BMGR_BOARD=<bmgr_board>` to `firmware/esp32/boards/<profile>/bmgr.env`.
2. Put the chip, bus, pin and peripheral definitions in the BMGR package. Put its hardware defaults in `sdkconfig.defaults.board`. Use the profile's `sdkconfig.defaults` for the target, `CONFIG_HG_BOARD_NAME` and application settings such as the OTA partition table and [network buffers](#network-buffers).
3. Add `board.json` in the profile directory with the installer title, a one-line summary and a link to the wiring in [hardware.md](hardware.md). Set `ready_made` to true for an all-in-one board.
4. Build the profile. Optionally add a simulator profile to `BOARDS` in `python/hermes_gadget/sim/runner.py`. Complete the [board contribution checklist](../CONTRIBUTING.md#adding-a-board).

## Check a hardware driver

- Confirm pin functions against the manufacturer's schematic for the exact board revision. Guard absent pins before GPIO access or bit shifts. Record voltage-divider ratios and signal polarity explicitly.
- Expose only capabilities the circuit supports. A panel power rail does not imply device shutdown, and a battery ADC does not establish charging state or battery percentage.
- Check timing against the configured FreeRTOS tick rate. `pdMS_TO_TICKS(3)` is zero at 100 Hz; use a delay that guarantees the hardware's minimum interval. Exercise immediate sleep/wake and repeated brightness changes, not only a normal boot.
- Use the APIs from this project's ESP-IDF version. Build the affected profile locally. For a shared code change, add the `full-ci` label so CI builds every board, as [development](development.md#test-suites) describes.
- Pin the manufacturer's source revision for initialization sequences and drivers. Follow the [licensing requirements](../CONTRIBUTING.md#licensing), including source notices and distribution packages.
- Record physical results with the [hardware checklist](hardware-validation.md#record-a-physical-test). If hardware is unavailable or testing is incomplete, state that limitation and retain experimental status.

## A different display

Define the panel controller, bus, color order, address gaps and orientation in `display_lcd`. BMGR's panel and touch factories apply the package's address and coordinate offsets. Set `CONFIG_HG_DISPLAY_ROUND=y` for a round UI. The CoreS3 overlay has a panel factory that uses the touch firmware's panel hints and probes the LCD over 3-wire SPI when the touch ID is unfamiliar.

`BmgrDisplay` in `firmware/esp32/main/port_bmgr.cpp` uses the native panel handles. SPI, QSPI and I80 stage DMA transfers through `hg::BandFlush` so the buffer stays valid until transfer completion. The T-Display-S3's AW9364 uses its BMGR brightness function, which maps percentages to the one-wire controller's 16 steps. Other boards can use PWM, a GPIO, a GPIO expander, a panel command or the CoreS3 power controller. Test zero, intermediate and full brightness on the board.

Implement `hg::Display` (`firmware/core/include/hg/hal.hpp`):

| Method | What it must do |
|---|---|
| `info()` | Width, height, whether to store pixels byte-swapped (most SPI panels want big-endian RGB565, so return `swap_bytes = true`), whether a backlight can be dimmed, and whether the panel is `round` |
| `framebuffer()` | An RGB565 buffer allocated by the port. It holds the whole panel, or a band of rows when `framebuffer_rows()` says so |
| `flush(y0, y1)` | Push full-width rows `[y0, y1)` to the panel |
| `set_backlight(percent)` | Optional |
| `framebuffer_rows()` | Optional. Rows the framebuffer holds, or `0` (the default) when it holds the whole panel. Return a band on a board that cannot spare a whole-panel buffer: the UI then draws each changed band once per window (see below) |
| `set_frame_origin(y)` | Optional. Maps the framebuffer onto panel rows `[y, y + framebuffer_rows())` for later draws and flushes. Only means something with a banded `framebuffer_rows()` |
| `take_redraw_request()` | Optional. `true` once when a lost transfer left the panel stale and the buffer holds no rows to resend; the UI answers by redrawing the whole screen |

A board without PSRAM can set `frame_rows` to reserve part of the framebuffer before Wi-Fi and the app's worker tasks start. The core redraws each changed band and requests a fresh paint after a stalled transfer. Banded displays skip full-frame image overlays. The CYD and AI Passport use bands. Cardputer ADV reserves a full internal framebuffer early.

For a monochrome or e-paper display, convert RGB565 in `flush()`. For a round display, the UI draws inside the inscribed square. Try the layout with `sim-466x466-round`.

## Network buffers

lwIP's default TCP window and send buffer are 5,760 bytes. One connection can't move more than that per round trip, so on a link with a long round trip, such as a phone hotspot (120 to 175 ms), the gadget's WebSocket tops out between about 33 and 48 KB/s. Microphone audio at 24 kHz needs 48 KB/s, so the device drops recording frames (`hg: recording: N of M audio frames not sent`). Replies sent as Opus need only about 3 KB/s and aren't affected.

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

The AXP2101's fuel gauge can read well off on a given cell. Set `battery_curve` and `battery_charge_curve` on the power device to comma-separated `millivolts:percent` pairs measured on its own cell. The driver uses those curves to turn voltage into a percentage.

The core enters doze while the screen is off, the gadget is idle and the power port reports battery power. A profile can enable `light_sleep` with `CONFIG_PM_ENABLE` and `CONFIG_FREERTOS_USE_TICKLESS_IDLE`. Configure `touch_wakeup`, `touch_wake_gpio` and `CONFIG_PM_LIGHT_SLEEP_CALLBACKS` for boards whose touch report expires before the next poll. The touch interrupt becomes a level wake source during light sleep, and the sleep exit hook prompts a read. The `touch_wake` setting controls this behavior. A Wi-Fi join can temporarily hold the chip awake, in which case the touch keeps using its GPIO edge interrupt.

Wi-Fi power save follows the same state on every ESP32 board (`firmware/drivers/wifi_power.hpp`, applied in `port_wifi.cpp`). Plugged in, on a board that can't tell, or during a turn, it is off (`WIFI_PS_NONE`), so reply audio doesn't arrive in bursts. On battery it is `WIFI_PS_MIN_MODEM`. While `App::dozing()` and `App::traffic_at()`, the last message from Hermes other than its heartbeat ping, is at least 10 s old, it is `WIFI_PS_MAX_MODEM`, with the listen interval of 3 beacons that `Wifi::configure` asks for when joining. The screen lighting, a turn, or another message goes back to minimum at once, and the `wifi_deep_sleep` setting off (`App::wifi_deep_sleep()`) never goes past it. Each switch logs `hg.wifi: power save: off|min modem|max modem`.

A board with PSRAM can reach Hermes over a Tailscale tailnet when its build enables `CONFIG_HG_TAILNET`. The port adds the `tailnet` and `ts_key` settings and calls `App::on_tunnel(up, detail)` as the tunnel to the Hermes host changes. With `tailnet on` the app waits for the tunnel before connecting. [Hardware verification](hardware-validation.md#tailnet)

The AXP2101 implementation is in `firmware/drivers/axp2101.cpp`, with the ESP32 I2C connection in `port_power.cpp`. It leaves charger settings and supply rails unchanged. The core reports unavailable sensor values as JSON `null` to replace earlier readings at the gateway.

The `m5_cores3` factory prepares the required audio supplies, boost and AW9523 reset outputs before display, touch and audio initialization. `CoreS3Control` routes brightness through AXP2101 DLDO1 and sequences the on-demand GC0308 camera. Its masked writes preserve adjacent outputs. `audio_dac` selects AW88298 and the microphone uses ES7210. Host tests cover the port's register helpers and panel probe. Record the electrical result on the board.

A display that advertises `has_backlight` must accept zero percent to turn dark. An OLED or AMOLED driver sets `emissive`, so the UI draws its background true black and leaves those pixels unlit. `screen_timeout` dims and then darkens an idle display while keeping the device connected. Raw touch drivers should use `TouchGestures`, which consumes the first touch when waking. Button input through `App::on_button` does the same.

## Motion

Boards with an accelerometer can offer face-down sleep. Set `DeviceProfile::motion_sensor` when the sensor starts, and call `App::on_motion(x_mg, y_mg, z_mg)` from the app task 5-25 times a second with lightly smoothed milli-g values in the device frame: `+x` towards the right of the picture, `+y` towards its top, `+z` out of the screen towards the viewer. A board lying flat with the screen up reads about `(0, 0, +1000)`. Samples older than two seconds are ignored, so a stalled sensor cannot keep the screen dark.

`firmware/drivers/qmi8658.cpp` with `port_motion.cpp` is the QMI8658 reference: a 10 Hz task reads the chip on its own device handle on the shared I2C bus, and the app loop polls it and forwards only new samples. Set the I²C address, source axes and signs in the `imu` descriptor. Add the `imu` entry only after `diag` confirms the axes on a real board: lying face down, `motion.z` reads near `-1000`; lying screen up, near `+1000`; standing with the picture's top edge up, `motion.y` near `+1000`. The `face_down_sleep` setting turns the sleep on; it is off by default. On a board that can sleep face down, the console's `status` includes `"face_down": true|false`.

A 10 Hz motion task wakes a light-sleeping chip every 100 ms. A slower poll while dozing must stay under the core's two-second stale limit, or the screen lights.

## Clock

Boards with a display can offer the resting clock ([using-gadget.md](using-gadget.md#resting-clock)). Implement `System::wall_time(WallTime&)` (`hal.hpp`) to return the local time; it returns false until the port knows the time, and the clock face stays off until then. On the ESP32 port, `port_time.cpp` is the reference: the `rtc` descriptor supplies the PCF85063 or RX8130 address on the BMGR I²C bus. At boot the port probes the RTC and seeds the system clock from its UTC time — a chip that does not answer, one whose backup power was lost, or one that holds an impossible time (a digit past 9, a day past the month's end) is skipped and the port waits for the network instead. While the `clock` setting is above 0 and the network is up, SNTP (`pool.ntp.org`) runs, and each sync writes the time back to the chip. The `timezone` extra setting is a POSIX TZ string applied through `TZ` and `tzset()`; a string newlib cannot read means UTC.

## Audio through a codec chip

Declare codecs as BMGR `audio_dac` and `audio_adc`, with their I²C and I²S peripherals. Hermes uses one duplex ES8311 session when the devices share an I²C bus and address and the DAC has its reference channel disabled. Specify ES7210 input channels with `adc_cfg.label`. The SenseCAP Watcher board factory probes its supported ADC revisions before starting the codec.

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

- **Touch screen.** `TouchGestures` turns native `lcd_touch` samples into logical input. A hold is Talk, a tap answers yes, a swipe down cancels and a sideways swipe opens the profile grid. The Spotpear muma and 1.28-BOX declare a dedicated touch bus. Set `CONFIG_HG_TOUCH_PPI` for tap target sizing. The UI assumes 200 PPI when it is zero.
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
