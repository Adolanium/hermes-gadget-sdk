# Changelog

## Unreleased

### Fork integration

- Test the SDK against Hermes Agent v0.23.6. A typed `/new` still asks for confirmation when Hermes reset the previous busy session directly after a CANCEL hold.
- Keep microphone recordings through a dropped connection on devices with enough free PSRAM. A finished recording waits up to 45 seconds for reconnection before it is discarded. Slow sends retry from the buffer. Adapted from BrOrlandi's [#267](https://github.com/Adolanium/hermes-gadget-sdk/pull/267).
- Save the status and recent log of a connected, paired gadget over the network with `hermes gadget diag <device>`. Adapted from Adolanium's [#281](https://github.com/Adolanium/hermes-gadget-sdk/pull/281).

- Show command approvals verbatim when the command fits, require the host to approve commands the display cannot show in full, and bind answers to the request ID on Hermes versions with approval cards. Withdraw expired prompts and discard them when a device is unpaired. Backported from [Adolanium](https://github.com/Adolanium/hermes-gadget-sdk/commit/716fac5), [momoshamiko](https://github.com/Adolanium/hermes-gadget-sdk/commit/729ff06) and [ai-ag2026](https://github.com/Adolanium/hermes-gadget-sdk/pull/323).

- Keep `hermes gadget update --latest` from downgrading a device or guessing at an unknown firmware version. `--force` overrides the version comparison. Backported from mforce's [#197](https://github.com/Adolanium/hermes-gadget-sdk/pull/197).

- Integrate upstream/main at `66b4af0f51485830b9598669869a82374d5fcb2a`: AMOLED-1.75C battery curves, the optional per-device battery log, battery indicator follow-ups and a dark screen that stays dark through reconnects. A screen turned off with PWR now also stays off while Wi-Fi or Hermes drops and comes back; prompts, Wi-Fi setup and updates still wake it.

- Retry Windows file-lock contention without a ten-attempt cutoff, retain encoder detents while the app queue is full, stop on failed CPU frequency locks, and avoid rereading firmware images for OTA status updates or while `hermes gadget update` waits for an offline device. Clarify pairing-code expiry and simulator write errors.

- Address PR #4 review findings: serialize device and OTA files across processes, keep active pending gadgets visible, restore Linux releases after start failures, harden QR/NVS bounds, preserve partial audio transfers, queue encoder edges and clean up failed display initialization. Simulator storage failures are propagated with ABI 7. Hardware behavior remains subject to physical validation.

- Integrate upstream/main at `d0b317acda21eed50bc4fb2e6514ed632adba730`, retaining the fork's selectable faces, full AMOLED-1.8 layout, physical key controls, local mute, reading controls, large text and Spanish interface. Audio codec parameters and streaming pacing use the upstream implementation, with review fixes for partial I2S transfers, WebSocket receive serialization and retry timing. The AMOLED-1.8 migration needs a new physical audio and power report.
- Gateway setup preserves Hermes's selected TTS provider and voice instead of forcing Ximena. Optional per-device provider overrides remain available and their additional Hermes hooks are checked at startup.
- Keep the AXP2101 power-key latch protection: an I2C clear failure must not report the same short press repeatedly.

### Hardware and setup

- Board support for the Elecrow CrowPanel 5.0-inch HMI (DIS07050H): 800×480 ILI6122/ILI5960 RGB panel, GT911 capacitive touch, ESP32-S3-WROOM-1-N4R8 with 8 MB PSRAM. The shared RGB display driver now also drives a panel with no command bring-up, expander or enable line (the ILI6122) alongside the CrowPanel 2.1-inch's ST7701-over-PCF8574 path, and takes its scanout timings and red/blue order from the board config. The touch driver reads its IRQ pin from the board config instead of a fixed GPIO. Experimental: a boot smoke check passed, but rendering, colours, brightness and touch coordinates are not yet verified. Contributed by Richard Ahlquist (@rahlquist).
- The AMOLED-1.75C (SKU 33691) has a physical report in the hardware verification guide. It covers the whole checklist on a working branch rather than a build of `main`, and found the refused OTA updates and the freeze after a Wi-Fi loss that are fixed under Firmware. The port stays experimental. Contributed by Antonio Lourenco (@tozes).
- Show a QR code on the Wi-Fi setup screen so a phone camera can join the gadget's temporary network without typing. The code encodes the network name and password with the standard `WIFI:` scheme. The instructions stay printed beside it, since the phone still opens the setup address and some phones cannot scan. Screens without room for a scannable code beside the instructions keep the text-only screen.
- Boards whose AXP2101 fuel gauge reports no valid estimate, such as the AMOLED-1.75C where it is never initialized and reads 0 on a full cell, now estimate the battery percentage from the cell voltage, so the low-battery reminder no longer sticks on a full battery. Contributed by MacroAnarchy.

### Firmware

- A dark screen stays dark while Wi-Fi or the connection to Hermes drops and reconnects; it used to light up and, without a screen timeout, stay on until someone turned it off. Contributed by Antonio Lourenco (@tozes).
- The AMOLED-1.75C shows its battery percentage from a discharge curve measured on its 500 mAh cell, smoothed over a minute and never rising on battery, instead of the AXP2101 gauge, which read up to 14 points low on this cell, or the linear voltage estimate used when the gauge is invalid, which was off by up to 13 points. While charging it follows a charge curve measured on the same cell, never falling, and shows 100 once charging is done; `diag` reports the PMIC's charge current limit. Builds on the voltage fallback for invalid gauge readings. Contributed by Antonio Lourenco (@tozes).
- Boards with a separate ES7210 microphone ADC (the AMOLED-1.75 and 1.75C, the 1.85C V2 and the LCD-1.54) power it down between recordings instead of running and reading it continuously, which saves battery. Recording starts by draining the audio the I2S channel kept while the ADC was off and dropping 20 ms while it settles. Boards whose microphone shares the speaker's codec keep reading continuously. Contributed by Antonio Lourenco (@tozes).
- Boards that report a battery percentage show it at the top of the screen: a battery icon and the percentage in the title bar, or centred at the top edge of round displays, green while charging and red at 10 percent or less without USB. Selecting **Battery and power** in device settings cycles it through icon only, percentage only, both and off, when the board has a percentage to show; the console takes `set battery_display icon|percentage|both|off`. It is off by default and the choice survives restarts. Contributed by Antonio Lourenco (@tozes).
- On battery, Wi-Fi retries back off from 3 s to 30 s, like the Hermes reconnect, instead of trying every 3 s, so a long stretch without coverage costs little. Plugged in, they stay at every 3 s. Contributed by Antonio Lourenco (@tozes).
- AMOLED boards (the 1.75, 1.75C and 1.8) draw the background true black instead of near black, so those pixels stay off and draw no power. Backlit LCDs keep the near-black background. Display drivers opt in with `DisplayInfo::emissive`. Contributed by Antonio Lourenco (@tozes).
- Battery life on the AMOLED-1.75C: the speaker amplifier is powered only while sound plays, and the CPU scales down to 80 MHz when idle instead of running at 240 MHz. AMOLED panels also switch their output off during screen sleep, not only their brightness. Contributed by Antonio Lourenco (@tozes).
- The AMOLED-1.75C's PWR key puts the screen to sleep and wakes it with a short press. Only the AXP2101 sees this key, so the firmware enables the PMIC's short-press interrupt and polls it every 100 ms; holding PWR keeps the PMIC's own power behavior. Contributed by Antonio Lourenco (@tozes).
- The `diag` report's I2C scan no longer gives up at the first probe that times out. On the AMOLED-1.75C it reported `bus stuck` after `0x18` while the AXP2101 at `0x34` was answering battery reads. A probe waited 10 ms, a single tick at the firmware's 100 Hz tick rate, which can run out before the transfer ends; a probe also times out while touch, codec or battery reads hold the bus. Each address now gets up to three 50 ms tries. An address that never answers is listed as `timeout at 0x19` and the scan goes on; only four in a row end it, as `bus stuck at` the first of them. `hermes-gadget diag` now separates the entries with commas. The scan is host-tested.
- A weak or lost Wi-Fi link no longer freezes the device until a hard reset. Closing the WebSocket used esp_websocket_client_close(), which sends its close frame with no time limit and blocked the app task, and with it the screen, touch and Wi-Fi retries, on a dead link. Sends now run on their own task with a 2 s limit, so a slow link no longer stalls the screen either, and a lost connection is noticed even when its event can't be queued. Contributed by Antonio Lourenco (@tozes).
- A console command that times out no longer leaves the app task writing its reply into freed memory. The request slot is shared by both tasks and freed by whichever finishes last, so a late reply is dropped instead of corrupting the stack. The slot is host-tested.
- The device refuses an over-the-air image built for another board, by reading the `HGBOARD=` tag as the image streams in, so a wrong image can no longer reach Wi-Fi and Hermes and pass the rollback check. The plugin's own check stays as the first line.
- Builds from `main` with that board check no longer refuse every over-the-air update with "the image is for , not this board". The check's search text put a nameless copy of the `HGBOARD=` tag in every image, ahead of the real one, and the device stopped at it. Images now carry the tag once, and the device, the plugin and the release packager skip a nameless tag in images built before this fix. Contributed by Antonio Lourenco (@tozes).
- A setting that cannot be saved is reported: `set` answers `@error could not save <key>`, a device key that cannot be saved is logged as an error, and a key longer than NVS allows is refused instead of silently cut.
- The CrowPanel 2.1 no longer drives GPIO 0, its BOOT key, high, so pressing BOOT while it runs no longer shorts a driven output to ground. The RGB panel setup left the display-enable pin at zero, which claimed GPIO 0 and made the ST7701 driver turn the screen on through that pin. The panel now has no enable pin, and the driver sends the display-on command over the 3-wire link instead. Not yet checked on a board.
- Display transfers no longer race their own DMA: the AMOLED-1.75/1.75C/1.8 and T-Display-S3 drivers now use the same band-by-band flush as the SPI panels, so a late or failed transfer pauses or stops drawing instead of refilling a buffer the DMA is still reading. The CrowPanel RGB path reports a failed flush or backlight change once instead of rebooting, and a display that fails to start leaves the gadget running without a screen (USB console and Wi-Fi still work) instead of rebooting in a loop. A touch task that cannot start is reported as a failed input.

### Linux

- The Raspberry Pi installer installs the release's pinned Python dependencies from a hash-checked lock file shipped in the package, wheels only, so a Pi runs exactly what CI tested instead of whatever PyPI serves that day. The release workflow runs the container install test before publishing.
- The Raspberry Pi installer checks that a new release answers on its control socket before calling the update done, and goes back to the previous release when it does not, matching the firmware's rollback. `sudo hermes-gadget-device rollback` swaps the current and previous releases by hand. A dependency installation that fails is removed instead of blocking the next attempt, the newest three releases are kept, and a release that keeps crashing at startup stops being restarted after five tries.

### Hermes plugin

- `battery_log: true` in the gadget platform's `extra` keeps each paired device's battery readings (voltage, percent, charging, USB power) in a CSV under the plugin's data directory, a row every 30 seconds, to calibrate a board's battery percentage from a full discharge. Off by default. Contributed by Antonio Lourenco (@tozes).
- Spoken replies stay paced after the text-to-speech producer pauses. A sign error in the hub's stall handling let the rest of a reply go out in one burst after the first pause, which could overflow a device's speaker buffer. A fake-clock test now holds every frame within the playback lead, before and after a stall.
- Enrollment by unapproved devices is bounded: at most 16 may wait to be paired, 4 per network address, and an unapproved record expires an hour after the device's last contact. `hermes gadget pair --yes` approves blindly only when one device is waiting; `hermes gadget pair <device>` picks one. `hermes gadget devices` marks devices still waiting to pair.
- `hermes gadget forget` takes effect on a running gateway. The device store re-reads `devices.json` before every operation and writes through a per-process temporary file, so the gateway no longer keeps a stale copy of a forgotten key or writes it back when the device reconnects.
- The plugin checks, before the gateway creates the adapter, that this Hermes still has every module and private adapter hook it relies on, and fails with a message naming what is missing and the Hermes commit it was tested against. The tested commit lives in `plugin/compat.py`, and a test keeps it equal to the CI pin.

### Tools and documentation

- The changelog check skips Dependabot's pull requests and reads the `no-changelog` label live, so adding the label and re-running the job is enough.
- CI pins every action to a commit and PlatformIO to a version, gives every job a timeout, and checks that each pull request adds a changelog line (or carries the `no-changelog` label). A release now requires successful CI and Hermes runs on the tagged commit and a `CHANGELOG.md` section for the version, which opens the release notes. The security policy covers `linux/`.
- The Linux guide names the real approval command, `hermes gadget pair`. A test now checks that every `hermes gadget` and `hermes-gadget` command in the guides exists in the CLIs.

## 0.2.0

### Hardware and setup

- Add firmware profiles for Waveshare AMOLED-1.75C, Espressif ESP32-S3-BOX-3, M5Stack CoreS3, and LilyGO T-Display-S3. The release now covers seven ESP32-S3 profiles.
- Add phone-based Wi-Fi setup and recovery, including the dual-stack socket fix that allows IPv4 setup clients.
- Add on-device settings, hardware checks, and board-specific battery, brightness, and power controls.
- Provide Linux ARM64 packages for the experimental Raspberry Pi 4/5 client, including a service installer, updates, optional USB audio, GPIO controls, and display support.

### Tools and documentation

- Add a face generator and interactive feature picker. Copied commands preserve the image path, crop, rendering settings, and selected feature positions.
- Update the website, guided browser installer, and simulator conversation view. Publish setup, troubleshooting, hardware, and development guides with search.
- Add Home Assistant and MQTT examples and a Tailscale Funnel remote-access guide.
- Bundle third-party licenses and notices with firmware and Linux packages, with a license archive link in the installer.
- Add contribution requirements and automated documentation checks. CI discovers firmware profiles directly from PlatformIO.

### Upgrade and verification

Use the [browser installer](https://adolanium.github.io/hermes-gadget-sdk/installer.html) for USB installation. Existing devices can use `hermes gadget update <device> --latest`. Install the matching plugin using the commit-pinned command in the release notes. See [Linux installation and updates](docs/linux.md) for Raspberry Pi packages.

Hardware ports remain experimental until a complete physical report is recorded for the exact revision. The T-Display-S3 has a contributor-reported smoke check, but no complete verification report. Software tests and successful builds do not establish physical hardware verification; see [hardware capabilities and verification](docs/hardware-validation.md).

### Contributors

Thanks to [Angel Moreno (@Angel-M-R)](https://github.com/Angel-M-R) for the phone setup fix, [@rushter777](https://github.com/rushter777) for the face generator and picker, [Richard Ahlquist (@rahlquist)](https://github.com/rahlquist) for the T-Display-S3 port, and [Don F. Irwin (@0xdfi)](https://github.com/0xdfi) for the Funnel guide.

Earlier release notes: [0.1.1](https://github.com/Adolanium/hermes-gadget-sdk/releases/tag/v0.1.1) and [0.1.0](https://github.com/Adolanium/hermes-gadget-sdk/releases/tag/v0.1.0).
