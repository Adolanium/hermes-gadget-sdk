# Supported hardware

Compare the available hardware profiles below. To try Hermes Gadget without a board, start with the [desktop simulator](desktop.md).

Hardware ports remain experimental until the [verification table](hardware-validation.md) links a complete physical report for the exact model and revision. CI builds and simulator tests check software behavior; they do not verify physical hardware.

## ESP32-S3 boards

| Board | Controls | Audio |
|---|---|---|
| [M5Stack Cardputer v1.1](hardware.md#m5stack-cardputer-v11) | Hold G0 to talk, Tab for settings, Fn+Esc to cancel | SPM1423 and NS4168. Experimental, USB updates only |
| [M5Stack Cardputer ADV / Stamp-S3A](hardware.md#m5stack-cardputer-adv) | Hold G0 to talk; keyboard to type; Fn+Esc cancels; Fn+; / Fn+. scroll; Tab opens settings | Onboard ES8311 microphone and speaker. Experimental; ADV only |
| [Waveshare ESP32-S3-LCD-1.54](hardware.md#waveshare-esp32-s3-lcd-154) | Hold BOOT to talk | Onboard microphones and speaker |
| [Waveshare ESP32-S3-Touch-LCD-1.83](hardware.md#waveshare-esp32-s3-touch-lcd-183) | Hold the screen or BOOT to talk; PWR turns the screen off and on | Onboard microphones and speaker. Experimental |
| [Waveshare ESP32-S3-Touch-LCD-1.46](hardware.md#waveshare-esp32-s3-touch-lcd-146) | Hold the screen or BOOT to talk; PWR turns the screen off and on, and a hold powers off on battery | Onboard microphone and speaker; battery voltage. Experimental |
| [Seeed Studio SenseCAP Watcher W1-A](hardware.md#sensecap-watcher-w1-a) | Hold the screen to talk; rotate the wheel to scroll; press the wheel or swipe down to cancel | ES8311 speaker and ES7243E microphone. Battery voltage and power-off. Keeps Seeed's factory data partition. Experimental |
| [Waveshare ESP32-S3-Touch-LCD-1.47](hardware.md#waveshare-esp32-s3-touch-lcd-147) | Hold the screen or BOOT to talk (no microphone, so it reports that); swipe down cancels; USB console for text | No onboard microphone or speaker. Experimental |
| [Waveshare ESP32-S3-Touch-AMOLED-1.32](hardware.md#waveshare-esp32-s3-touch-amoled-132) | Hold the screen or BOOT to talk; PWR turns the screen off and on, and a hold powers off on battery | Onboard microphone and speaker. Experimental |
| [Waveshare ESP32-S3-Touch-AMOLED-1.43C](hardware.md#waveshare-esp32-s3-touch-amoled-143c) | Hold the screen or BOOT to talk | Onboard microphones and speaker. Experimental |
| [Waveshare ESP32-S3-Touch-AMOLED-1.75](hardware.md#esp32-s3-touch-amoled-175) | Hold the screen to talk; lay it face down to sleep (off by default) | Onboard microphones; speaker output |
| [Waveshare ESP32-S3-Touch-AMOLED-1.75C](hardware.md#esp32-s3-touch-amoled-175c) | Hold the screen to talk; PWR turns the screen off and on | Onboard microphones and speaker |
| [Waveshare ESP32-S3-Touch-AMOLED-1.8 (V2)](hardware.md#esp32-s3-touch-amoled-18) | Hold the screen or BOOT to talk; PWR cancels | Onboard analog microphone; speaker output |
| [Waveshare ESP32-S3-Touch-AMOLED-2.06 (watch)](hardware.md#esp32-s3-touch-amoled-206) | Hold the screen or BOOT to talk; PWR turns the screen off and on | Onboard microphones and speaker |
| [Waveshare ESP32-S3-Touch-AMOLED-2.16](hardware.md#esp32-s3-touch-amoled-216) | Hold the screen or BOOT to talk; PWR turns the screen off and on | Onboard microphones; speaker output |
| [Waveshare ESP32-S3-Touch-LCD-1.85C V2](hardware.md#waveshare-esp32-s3-touch-lcd-185c-v2) | Hold the screen or BOOT to talk | Onboard microphones; speaker output, with a speaker in the speaker-box version |
| [Espressif ESP-VoCat v1.2](hardware.md#esp-vocat) | Hold the screen or BOOT to talk; swipe down to cancel | Onboard microphones and speaker |
| [Waveshare ESP32-S3-Knob-Touch-LCD-1.8](hardware.md#waveshare-esp32-s3-knob-touch-lcd-18) | Hold the screen to talk; the knob scrolls; BOOT also works as TALK | Onboard PDM microphone; **no speaker output** (the port doesn't drive the headphone DAC; replies are text only) |
| [Xorigin AIPI Lite](hardware.md#xorigin-aipi-lite) | Hold BOOT to talk; the power key cancels | Onboard microphone and speaker |
| [Spotpear ESP32-S3-1.28-BOX](hardware.md#spotpear-esp32-s3-128-box) | Hold the screen or BOOT to talk; swipe down to cancel | Onboard microphone and speaker; battery |
| [Spotpear ESP32-S3-1.54 muma](hardware.md#spotpear-esp32-s3-154-muma) | Hold the screen or BOOT to talk; swipe down to cancel | Onboard microphone and speaker |
| [Espressif ESP32-S3-BOX](hardware.md#esp32-s3-box) | Hold the screen or BOOT to talk | Onboard microphones and speaker. Experimental |
| [Espressif ESP32-S3-Korvo-2](hardware.md#esp32-s3-korvo-2) | Hold the screen to talk | Onboard microphones and speaker. Needs the LCD sub-board. Experimental |
| [LCDWIKI ES3C28P](hardware.md#lcdwiki-es3c28p) | Hold the screen or BOOT to talk; swipe down to cancel | Onboard microphone; speaker output. Experimental |
| [Espressif ESP32-S3-BOX-3](hardware.md#esp32-s3-box-3) | Hold the screen or BOOT to talk | Onboard microphones and speaker |
| [ESP-SparkBot ESP32-S3-N16R8](hardware.md#esp-sparkbot) | Hold BOOT to talk; USB console for other controls. Touch input is not implemented. Experimental | Onboard ES8311 microphone and speaker |
| [M5Stack CoreS3](hardware.md#m5stack-cores3) | Hold the screen to talk | Onboard microphones and speaker; battery management |
| [M5Stack StickS3](hardware.md#m5stack-sticks3) | Hold KEY1 to talk; KEY2 cancels; face-down sleep | Onboard microphone and speaker; battery. Experimental |
| [M5Stack StopWatch](hardware.md#m5stack-stopwatch) | Hold the blue key or the screen to talk; yellow cancels; red turns the screen off and on | Onboard microphone and speaker; battery. Experimental |
| [LilyGO T-Display-S3](hardware.md#lilygo-t-display-s3) | BOOT and Button2; send text through the USB console | No onboard microphone or speaker |
| [Elecrow CrowPanel 2.1-inch HMI](hardware.md#elecrow-crowpanel-21-inch-hmi) | Touch screen and rotary knob; send text through the USB console | No onboard microphone or speaker |
| [Elecrow CrowPanel 5.0-inch HMI](hardware.md#elecrow-crowpanel-50-inch-hmi) | Touch screen; send text through the USB console | No onboard microphone or speaker |
| [OpenGND S1](hardware.md#opengnd-s1) | Hold the top knob or touch screen to talk; rotary dial scrolls; SW3 cancels; SW4 toggles screen / holds to power off. Experimental | Onboard ES7210 dual microphones and ES8311 speaker (NS4150B amplifier); battery latch and voltage telemetry |
| [ESP32-S3 breadboard build](hardware.md#esp32-s3-breadboard) | Hold the wired TALK button | Wire the microphone and optional speaker |

## Classic ESP32 boards

| Board | Controls | Audio |
|---|---|---|
| [ESP32-2432S028 CYD (Cheap Yellow Display)](hardware.md#esp32-2432s028-cyd-cheap-yellow-display), two-USB ST7789 revision | BOOT to talk; send text through the USB console | No microphone fitted; a PDM MEMS part on the 4-pin header (PDM clock GPIO 22, data GPIO 27) is driven by the profile. The SC8002B amplifier behind the speaker header plays three boot beeps. The touchscreen is not used |

## ESP32-C3 boards

| Board | Controls | Audio |
|---|---|---|
| [FoloToy AI Passport](hardware.md#folotoy-ai-passport) | One tap on ok on the right side records and a second sends; holding it 800 ms cancels; the two keys above it scroll and pick in menus. Settings stay on the USB console, since the three keys share one ADC pin and the Talk+Cancel chord cannot assemble | One ES8311 for the analog microphone and the speaker. 500 mAh cell with a CW2017 gauge. No PSRAM, so no image replies: the screen draws text in bands and the speaker plays the spoken reply. Experimental; partial physical report on one unit |

## ESP32-P4 boards

| Board | Controls | Audio |
|---|---|---|
| [Elecrow CrowPanel Advanced 10.1-inch ESP32-P4](hardware.md#elecrow-crowpanel-advanced-101-inch-esp32-p4) | Hold the touch screen to talk; BOOT is configured as TALK | Onboard PDM microphone and I²S speaker output; STC8 battery/charger reporting |
| [Waveshare ESP32-P4-WIFI6-Touch-LCD-7B](hardware.md#waveshare-esp32-p4-wifi6-touch-lcd-7b) | BOOT is configured as TALK; GT911 touch is configured but not yet validated | ES7210 microphone ADC and ES8311 speaker codec; optional OV5647 still capture is experimentally verified |
| [M5Stack Tab5 (ST7121)](hardware.md#m5stack-tab5) | Hold the touch screen to talk; swipe down to cancel. No front key | ES7210 microphones and ES8388 speaker. Source build only |
| [Waveshare ESP32-P4-86-Panel](hardware.md#waveshare-esp32-p4-86-panel) | Hold the touch screen to talk; swipe down to cancel. The side BOOT key is not read | ES7210 microphones and ES8311 speaker (8 Ω connector); USB power or the base's 6–30 V input. Source build only |
| [Waveshare ESP32-P4-WIFI6-Touch-LCD-3.4C](hardware.md#waveshare-esp32-p4-wifi6-touch-lcd-34c) | Hold the touch screen to talk; BOOT is TALK. Touch and audio aren't verified on the board yet | ES7210 microphones and ES8311 speaker; USB power, no battery. Source build only; the C6 needs its own firmware first |

## ESP32-S31 boards

| Board | Controls | Audio |
|---|---|---|
| [Espressif ESP-Mosaico V1.2](hardware.md#esp-mosaico) | Hold the screen or the Function key to talk; swipe down to cancel | One ES8311 for the onboard microphone and speaker. Source build only (ESP-IDF 6.1.1); the USB-C port carries no console, so the console is on the back UART pads. Battery not read. Experimental: one owner reports that it works, without a full report yet |
| [Waveshare ESP32-S31-Touch-LCD-4.3C](hardware.md#waveshare-esp32-s31-touch-lcd-43c) | Hold the screen or BOOT to talk; swipe down to cancel, hold the title for settings | One ES8389 codec for the microphone and speaker; USB-C, DC or battery power, with the [battery level](hardware.md#battery-on-the-esp32-s31-touch-lcd-43c) read; microSD for the log. Source build only (ESP-IDF 6.1.1) until the next release; experimental, with a partial report from one unit |

Check the exact model and connections in [Hardware and wiring](hardware.md), then follow [Set up a board](setup-board.md). The browser installer lists profiles included in the latest published release. Newly merged profiles may need a [source build](development.md) until the next release.

Voice needs [speech recognition and text-to-speech configured in Hermes](connect-hermes.md#4-enable-speech). Boards without onboard audio can display replies and accept text through the USB console.

## Raspberry Pi

Raspberry Pi 4 and 5 have an experimental [Linux client](linux.md) for 64-bit Raspberry Pi OS Lite Trixie. Add USB audio, GPIO controls, or a display as needed. ARM64 release packages include the native core and a service installer.

See the [Linux guide](linux.md) for installation and peripherals, and the [verification table](hardware-validation.md) for testing status.

## Ports in other repositories

These run the device core from this repository on hardware it has no profile for. They are built, released and supported in their own repositories, and nothing here builds or tests them.

| Device | Port | Status |
|---|---|---|
| M5Stack CardputerZero (Raspberry Pi CM0, Linux, 320x170 display, keyboard, microphone and speaker) | [GottZ/hermes-gadget-cardputerzero](https://github.com/GottZ/hermes-gadget-cardputerzero): the core hosted natively on Linux as an app for the device's launcher and store. Hold TAB to talk, type on the keyboard, ESC goes back | Experimental. Its own [coverage table](https://github.com/GottZ/hermes-gadget-cardputerzero/blob/main/docs/coverage.md) says what ran on a device; there is no physical report in this repository |

## Other hardware

Other boards need a [port](porting.md). Check the existing wiring and driver support before choosing hardware with a different display, audio codec, or power controller.
