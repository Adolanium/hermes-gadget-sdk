# Hardware capabilities and verification

The Raspberry Pi 4/5 Linux port is experimental. ARM64 CI covers the native
core, service, package installation and updates. USB audio, GPIO, and display
tests use software drivers or test doubles. No physical Pi report is recorded.

Firmware builds and simulator tests check software behavior. A physical verification report records what worked on a particular board revision, wiring, and firmware commit. A passing build alone does not establish that a microphone, power circuit, or display works on a device.

## Current hardware

| Model | Display and input | Audio | Power support | Verification |
|---|---|---|---|---|
| OpenGND S1 (SKU-01) | NV3031A 320×240 IPS SPI; CST226SE touch (`0x5A`); top quadrature rotary dial + push (`KNOB`), `SW3` (`BACK`), `SW4` (screen sleep / power off) | ES7210 microphones (MIC1+MIC2) and ES8311 speaker (`amp_supply_v=3.3`, NS4150B PA on GPIO 45) | RTC-held `IO7` soft-power latch, 4:1 VBAT ADC, TP4056 `CHRG_STAT`, 2-stage RWDT supervisor (`ognd_pwr_sup`), UVLO < 3.25 V | Experimental; [partial physical report](#opengnd-s1-partial-physical-report) (boot, display, touch, encoder, Wi-Fi, settings, battery verified on one unit; live Hermes voice turn & OTA pending) |
| M5Stack Cardputer ADV, K132-Adv / Stamp-S3A | ST7789 240x135; G0 and TCA8418 keyboard; local ASCII editor | ES8311 microphone and speaker, BCLK-derived clock | Calibrated battery voltage and screen timeout; mechanical power switch; no charge-state or percentage | Experimental; [port status](#cardputer-adv-port-status); full physical checklist pending |
| ESP32-S3-DevKitC-1 N8R8 breadboard | Wired ST7789, TALK and CANCEL buttons | Wired I2S microphone; optional MAX98357A speaker | External power | CI build; physical report not recorded |
| Waveshare ESP32-S3-LCD-1.54, SKUs 33866/33867, and Touch-LCD-1.54, SKUs 33868/33869 | ST7789 240×240; BOOT, PLUS and PWR (screen on/off, hold to power off); CST816 touch on the touch SKUs | ES7210 microphones and ES8311 speaker | Calibrated voltage, charging signal, battery latch and screen timeout; idle CPU at 80 MHz and light sleep while dozing on battery; USB bypasses shutdown | CI build; physical report not recorded |
| Waveshare ESP32-S3-Touch-LCD-1.83, SKUs 32790/32791 | ST7789P 240×284; CST816D touch, BOOT and PWR (short press from the AXP2101 turns the screen off and on) | ES7210 microphones (MIC1 and MIC2) and ES8311 speaker; echo reference unused | AXP2101 voltage, charging and external power; ALDO1 at 3.3 V for the microphone; no measured battery curve; IMU, RTC and TF card unused | Experimental; firmware builds; not run on a board; full checklist not completed |
| Waveshare ESP32-S3-Touch-AMOLED-1.32 | CO5300 466×466; CST820 touch, BOOT, and PWR on GPIO 17 (short press turns the screen off and on, a hold releases the latch) | One ES8311 for the microphone and the speaker | GPIO 18 held high keeps the battery latch on; no battery voltage pin in the sources used here, so no percentage and no measured curve | Experimental; firmware builds; not run on a board; full checklist not completed |
| Waveshare ESP32-S3-Touch-AMOLED-1.43C | CO5300 466×466; CST820 touch and BOOT. Not the older 1.43 board | ES7210 microphones (MIC1 and MIC2) and ES8311 speaker; MIC3 playback reference unused | GPIO 18 held high enables the codec LDO; GPIO 4 reads the cell through a divider of two; GPIO 7 is low while charging; no latch and no measured curve | Experimental; firmware builds; not run on a board; full checklist not completed |
| Waveshare ESP32-S3-Touch-AMOLED-1.75 | CO5300 466×466; CST9217 touch, BOOT and PWR; QMI8658 motion sensor; PCF85063 RTC | ES7210 microphones and ES8311 speaker output | AXP2101 readings, ALDO1 at 3.3 V for the microphones, and local power-off; optional screen timeout; face-down sleep (off by default); resting clock (off by default) | CI build; physical report not recorded; the face-down sleep axes were checked on one unit (x standing, z face down; y derived, not measured; the 1.75C and the other QMI8658 boards not checked); the resting clock was checked on one unit (the PCF85063 sets the time at boot, network time sets the PCF85063, the face shows after the rest, a tap brings Ready back without recording; the settings item, hold to talk, the 12-hour format, the backlight level while the face shows and the 2.06 and 2.16 RTCs not checked) |
| Waveshare ESP32-S3-Touch-AMOLED-1.75C, SKUs 33691/33692 | CO5300 466×466; CST9217 touch, BOOT, and PWR short press for screen sleep | ES7210 microphones and ES8311 onboard speaker | AXP2101 readings, audio supply and local power-off; screen timeout; amplifier off between sounds; idle CPU at 80 MHz; battery percent from measured curves; light sleep while dozing on battery | Experimental; [SKU 33691 report](#waveshare-amoled-175c-physical-report) covers the checklist on a working branch, not a `main` build; PCB revision not marked |
| Waveshare ESP32-S3-Touch-AMOLED-1.8, V2 only | CO5300 368×448; CST820 touch, BOOT and PWR (CANCEL, through the TCA9554) | ES8311 analog microphone and speaker output | AXP2101 readings and local power-off; display/touch reset through a TCA9554 expander | Experimental; physical smoke check only (boot, display, I2C devices present, codecs and the touch, speaker and microphone tasks start); touch, microphone capture, speaker playback and battery not verified; full checklist not completed |
| Waveshare ESP32-S3-Touch-AMOLED-2.06 (watch) | CO5300 410×502; FT3168 touch, BOOT and PWR short press for screen sleep | ES7210 microphones and ES8311 onboard speaker | AXP2101 readings and local power-off; screen timeout; amplifier off between sounds; idle CPU at 80 MHz; Bluetooth build keeps touch interrupts active without light sleep; earlier battery figures apply to Wi-Fi only; phone relay (experimental, see [Bluetooth relay](protocol.md#relay-over-bluetooth)) | Experimental; [partial report](#waveshare-amoled-206-partial-physical-report): display, touch, buttons, voice turns and tap mode on USB power; [light sleep report](#waveshare-amoled-206-light-sleep-report): taps and buttons wake a dozing watch on battery; [battery report](#waveshare-amoled-206-battery-report): one full discharge, 8 h 14 min with light use; network loss and OTA not verified |
| Waveshare ESP32-S3-Touch-AMOLED-2.16, SKU 33969 | CO5300 480×480; CST9220 touch, BOOT and PWR short press for screen sleep | ES7210 microphones and ES8311 speaker output | AXP2101 readings and local power-off; battery header, battery operation not tested | Experimental; [physical smoke check](#waveshare-amoled-216-physical-smoke-check) on USB power only: boot, display, both codecs, the touch task, the AXP2101 and the Wi-Fi setup network start; [partial report](#waveshare-amoled-216-partial-physical-report) on 0.5.0: pairing, a complete voice turn with a spoken reply, device actions (`speaker.volume`) and a join to a real Wi-Fi network; touch coordinates, the PWR key, OTA, persistence and battery not verified; full checklist not completed |
| Waveshare ESP32-S3-Touch-LCD-1.85C V2 / PCB Rev2.0 only | ST77916 360×360 round QSPI LCD; CST816 touch and BOOT | ES8311 + ES7210 dual analog mic slots, NS4150B PA; mono transport; no software AEC | USB/battery switch; screen timeout; no battery telemetry or software shutdown | Experimental; [partial Rev2.0 report](#waveshare-185c-v2-partial-physical-report); full checklist not completed |
| Waveshare ESP32-S3-Touch-LCD-1.46, 1.46B and 1.46C, one wiki pin table | SPD2010 412×412 round QSPI, inversion off, no axis swap, no mirror; SPD2010 touch at 0x53, INT GPIO 4, a startup read if INT is already low, and another read while INT stays low after a failed read; BOOT on GPIO 0; PWR on GPIO 6 (short press turns the screen off and on, a hold releases the latch); 282 px/in from the diameter | MSM261S4030H0R on GPIO 15, 2 and 39, 24-bit sample in the right 32-bit slot (L/R tied to 3V3); PCM5101 speaker on GPIO 48, 38 and 47; no amplifier-enable pin | GPIO 7 held high keeps the battery latch on; battery voltage on GPIO 8 (divider of three, not metered); external power from a USB host; no charge signal; TCA9554 reset mask 0x03; backlight GPIO 5 active high; BLE phone link enabled; QMI8658, PCF85063, TF card and volume knob unused | Experimental; firmware builds, BLE pairing, reconnection and GATT console checked; full checklist not completed |
| Seeed Studio SenseCAP Watcher W1-A, hardware revision v0.2 | SPD2010 412×412 round QSPI, no D/C pin; SPD2010 touch on I2C1, read while PCA9535 P0.5 (INT) is low; wheel GPIO 41/42 and PCA9535 P0.3 button as CANCEL; PCA9535 at 0x21; camera/HX6538 and microSD unused and unpowered | ES8311 speaker; ES7243E (or ES7243) single microphone read from the right I2S slot | Battery voltage from GPIO 3 through the vendor divider; PCA9535 P1.2 latched at boot and released by Power off; charge state not reported; `nvsfactory` kept by its own partition table | Experimental; [partial physical report](#seeed-sensecap-watcher-partial-physical-report) on one unit: touch, wheel and its button, microphone, speaker, Power off and a full voice turn through a real gateway work; one brownout reset on battery and dropped playback audio seen; full checklist not completed |
| Waveshare ESP32-S3-Touch-LCD-1.47 (ESP32-S3R8, 16 MB flash, 8 MB octal PSRAM) | ST7789 path on a JD9853 panel, native 172×320 used landscape 320×172, axes swapped, column offset 34 on the short side, inversion off, landscape with no mirror on the panel or the touch report; AXS5106L touch at 0x63, RST GPIO 47, INT GPIO 48; BOOT on GPIO 0; 247 px/in from the diagonal | No onboard microphone or speaker | USB power; battery ADC and the microSD slot unused | Experimental; text only. On one ESP32-S3 rev v0.2 the boot log reports `st7789 172x320 ready`, `touch ready` and I2C `0x63`, and `diag` lists display st7789, no microphone, no speaker and touch. Before Wi-Fi is set, `status` reports `screen: setup`. On this unit the setup text read backwards until X was mirrored. Colour is still unchecked. Wi-Fi setup and pairing succeeded and one card was delivered. Taps did not register on the repeated-start read; the report read is now a stopped write then a read. The chip id read was `51 06 01`, and a swipe down then cleared that card. Colour, a tap, a prompt and a silent timer were not checked. The UI is now landscape so doubled text fits a line; that orientation is not checked yet. Battery and the microSD slot unused. Not verified |
| Waveshare ESP32-S3-Knob-Touch-LCD-1.8 (ESP32-S3R8, 16 MB flash, 8 MB octal PSRAM) | SH8601 360×360 round QSPI LCD; CST816S touch, rotary encoder and BOOT | One PDM microphone; no speaker output (the PCM5100A headphone DAC is not driven) | USB power; battery ADC, charging and haptics not read | Experimental; contributor smoke test (display, hold-to-talk touch, microphone capture through a voice turn with a text reply); full checklist not completed |
| Espressif ESP-VoCat, v1.2 only (ESP32-S3 rev v0.2, 16 MB flash, 16 MB octal PSRAM) | ST77916 360×360 round QSPI LCD; CST816S touch and BOOT | ES7210 microphones (MIC1 captured, mono transport) and ES8311 speaker through an NS4150B; MIC3 speaker loopback unused | GPIO power switches for the LCD/SD rail and the codec supply; battery, BQ27220 gauge and head touch pads not read; no software shutdown | Experimental; contributor smoke test on USB power (boot, display, both codecs, touch, Wi-Fi, pairing, a hold-to-talk voice turn); full checklist not completed |
| Elecrow CrowPanel Advanced 10.1-inch ESP32-P4 V1.1 | 1024×600 MIPI-DSI; GT911 touch; BOOT/TALK | PDM microphone; I²S speaker output | STC8 battery/charger status; uncalibrated | Experimental; [partial physical report](#crowpanel-advanced-p4-partial-physical-test-record): display/touch, normal speech submissions and speaker playback confirmed by the owner on an earlier build of the port, not this one; battery-only Wi-Fi startup issue remains unexplained; full checklist incomplete |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (SKU 32510; ESP32-P4 rev v3.2) | 1024×600 EK79007 MIPI-DSI; GT911 detected; BOOT | ES8311 speaker and ES7210 microphone codecs initialized | P4/C6 ESP-Hosted; 32 MiB NOR and PSRAM | Experimental; [bring-up](#waveshare-p4-7b-initial-bring-up) and [camera/online smoke test](#waveshare-p4-7b-camera-and-online-smoke-test): boot, panel/codec initialization, online status and OV5647 RGB565 capture verified; in a combined test the separate gateway handler wrote a valid 640×512 PNG; touch input, actual mic/speaker, OTA and full checklist remain unverified; image quality not reviewed |
| M5Stack Tab5, ST7121 glass (ESP32-P4 rev v1.3) | ST7121 720×1280 MIPI-DSI; ST7123-family touch | ES8388 speaker + ES7210 microphones | Not implemented (NP-F550 battery, INA226, IP2326 unused) | Experimental; [partial physical report](#m5stack-tab5-partial-physical-report): display, touch, microphones, speaker, Wi-Fi, pairing and voice turns confirmed; OTA, network recovery and the full checklist not completed |
| Waveshare ESP32-P4-86-Panel (ESP32-P4 rev v1.3, 32 MB flash) | ST7703 720×720 MIPI-DSI; GT911 touch | ES8311 speaker + ES7210 microphones | Mains or USB; no battery | Experimental; [partial physical report](#waveshare-esp32-p4-86-panel-partial-physical-report): display, touch, Wi-Fi, pairing, microphones and speaker confirmed; OTA, network recovery and the full checklist not completed |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-3.4C (SKU 31523; ESP32-P4 rev v1.3) | JD9365 800×800 round MIPI-DSI; GT911 touch; BOOT | ES8311 speaker + ES7210 microphone | USB power only; no battery connector or telemetry | Experimental; [partial physical report](#waveshare-p4-touch-lcd-34c-partial-physical-report): display and C6-hosted Wi-Fi confirmed by the owner; touch, microphone capture, speaker playback, OTA and the full checklist not completed |
| Espressif ESP-Mosaico, CoreBoard V1.2 only (ESP32-S31NRV16, 16 MB flash, 16 MB in-package PSRAM) | CO5300 480×480 over QSPI, no rotation; CST9220 touch (CST9217 report), no reset line; Function key (GPIO 7) as TALK | One ES8311 at 0x19 for the analog microphone and the NS4150B speaker amplifier | GPIO 60 board rail with a 50 ms soft start; POWER key handled by the SAM8108 in hardware; BQ27220 fuel gauge, IMU, magnetometers, vibration motor, NAND and expansion modules unused; USB-C (USB OTG) carries no console | Experimental; [first owner report](#espressif-esp-mosaico-first-physical-report) (screen, touch, audio and a button work); full checklist not completed |
| Waveshare ESP32-S31-Touch-LCD-4.3C (SKUs 36107, 36105, 36106; PCB revision not established) | 800×480 RGB565 RGB panel; GT911 touch; BOOT as TALK | One ES8389 codec for the microphone and speaker | USB-C, DC or single-cell battery power with a mechanical switch; BQ27220 battery voltage, percentage and charging; battery operation told from its current; no software shutdown | Experimental; [partial report](#waveshare-esp32-s31-touch-lcd-43c-partial-physical-report) on one unit: screen, touch, voice turns, speaker, SD card, Wi-Fi and running from the battery work; OTA, network recovery and the full checklist not completed |
| Xorigin AIPI Lite | ST7789 128×128; BOOT and power keys | One ES8311 for speaker and microphone | GPIO 10 power latch and power-off; battery level and charging not reported | Experimental; contributor smoke test on an earlier revision (boot, display and audio start, online pairing); microphone capture, colors, USB console and battery not verified on this revision |
| Spotpear ESP32-S3-1.28-BOX (SKU `sp-esp32-s3-1.28-box`) | GC9A01 240×240 round; CST816D touch on its own I2C bus, BOOT | One ES8311 for speaker and microphone | GPIO 3 battery latch and power-off; battery voltage on GPIO 1 (divider ratio 2, not measured) and charging on GPIO 41, active high | Experimental; firmware builds; not run on a board; full checklist not completed |
| Spotpear ESP32-S3-1.54 muma (touch version, SKU `sp-esp32-s3-1.54-muma`; ESP32-S3 rev v0.2; PCB revision not marked) | ST7789 240×240; CST816D touch on its own I2C bus, BOOT | One ES8311 for speaker and microphone | GPIO 3 battery latch and power-off; battery voltage (divider by two, inferred from upstream, not metered) and active-high charging signal; external power from the charging signal or a USB host; idle CPU at 80 MHz and light sleep while dozing on battery | Experimental; owner smoke test on two units on USB power (boot, display, touch, phone Wi-Fi setup, pairing, voice turns, agent-driven volume and brightness); battery readings on one unit: on USB `diag` showed 3418 mV, charging and external power; on battery the latch held and the Power page showed 3512 mV and Not charging; colors, touch coordinates, power-off, external power on battery and OTA not verified; full checklist not completed |
| Espressif ESP32-S3-BOX | ST7789 320×240, BGR, both axes mirrored; TT21100 touch and BOOT. Mute on GPIO 1 is left to the hardware circuit | ES7210 microphones (MIC1 and MIC2) and ES8311 onboard speaker | USB power; screen timeout. ICM-42607-P unused | Experimental; firmware builds; not run on a board; full checklist not completed |
| Espressif ESP32-S3-Korvo-2 with LCD sub-board (V3.0 or V3.1 main board, ESP32-S3-Korvo-2-LCD V1.0) | ILI9341 320×240, BGR, both axes mirrored, stock initialization; GT911 or TT21100 touch, X mirrored. ADC buttons unused | ES7210 microphones (MIC1 and MIC2) and ES8311 onboard speaker | TCA9554 enable, reset and backlight; battery voltage on GPIO 6 (divider of four, not measured); no charge pin and no software power-off. Camera, microSD and LEDs unused | Experimental; firmware builds; not run on a board; full checklist not completed |
| LCDWIKI ES3C28P (spec sheet CR2025-MI6872 V1.0; ESP32-S3 rev v0.2, 16 MB flash, 8 MB octal PSRAM; PCB revision not checked) | ILI9341V 240×320 IPS in portrait, X mirrored, BGR, inversion on; FT6336G touch at 0x38 (FT5x06 driver) and BOOT | One ES8311 for the analog MEMS microphone and the speaker; amplifier enable GPIO 1 active low, held on as a power rail; microphone gain 42 dB (at 24 dB speech peaked near −40 dBFS over a −78 dBFS floor) | Battery voltage on GPIO 9 (divider of two, from upstream, not metered); no charge pin and no software power-off. microSD, RGB LED and extension pins unused | Experimental; [physical report](#lcdwiki-es3c28p-physical-report) on one unit, from a local build of this profile with an extra display overlay and 4 MB OTA slots: display, touch, BOOT, voice turns, phone Wi-Fi setup, Wi-Fi recovery, battery operation, OTA and rollback, and a two-hour session; the battery percentage and an unapproved device's actions are not verified |
| Espressif ESP32-S3-BOX-3 | ST7789/TT21100 or ILI9342/GT911, detected through I2C; BOOT and touch gestures | ES7210 microphones and ES8311 onboard speaker | USB power; screen timeout | Experimental; [partial physical report](#espressif-esp32-s3-box-3-partial-physical-report) on one ILI9342/GT911 unit: boot, both codecs, the GT911, pairing that survives a reboot, complete voice turns, multiple profiles and profile pictures; display orientation, touch coordinates, BOOT, cancel, the mute button and OTA not verified; the ST7789/TT21100 revision not run on a board; full checklist not completed |
| ESP-SparkBot ESP32-S3-N16R8 | ST7789 240×240; BOOT | ES8311 microphone and speaker | USB powered; no battery controls | Experimental; N16R8 physical verification pending. The historical N32R8 report below does not verify this profile |
| M5Stack CoreS3 (K128) | ILI9342C/E 320×240, known touch-firmware hints or direct LCD register read-back; FT6336 gestures | ES7210 microphones and AW88298 speaker; **GC0308 camera** via the `camera.capture` action and a [camera mode check](#m5stack-cores3-camera-mode-check) | AXP2101 readings, backlight and local power-off; AW9523 reset/boost control | Experimental; [unknown touch firmware display check](#m5stack-cores3-unknown-touch-firmware-display-check), [speaker volume check](#m5stack-cores3-speaker-volume-check), [camera capture check](#m5stack-cores3-camera-capture-check) and [camera mode check](#m5stack-cores3-camera-mode-check) on ILI9342C units; the full physical checklist is not completed for either panel revision |
| M5Stack StickS3 (ESP32-S3-PICO-1-N8R8) | ST7789P3 240×135 landscape; KEY1 (TALK) and KEY2 (CANCEL) | One ES8311 for speaker and microphone; AW8737 amplifier enabled through the M5PM1 | M5PM1 LCD rail and amplifier switching; battery voltage (percent from the uncalibrated voltage curve), USB presence, active-low charge status and PM1 shutdown; BMI270 face-down sleep | Experimental; owner smoke test on one unit on USB power with commit `db847c8` (ESP-IDF 6.1): `diag` lists display st7789, microphone es8311, speaker es8311 and I2C devices 0x18, 0x68, 0x6e; display upright with correct colors and no edge stripe; Wi-Fi setup; voice turns through a Hermes gateway (microphone capture and spoken replies); KEY2 cancels a reply. With the battery and motion build on the same unit, on USB: `status` reported 3572 mV, charging and external power; the BMI270 loaded its image and read screen up z +1004, picture upright y +973, right edge up x +1013 and face down z -998 mg, so the axes need no remapping; with `face_down_sleep on`, lying face down reported `face_down` and darkened the screen. Off USB, the owner reports the Battery and power page working on battery power (not charging), and settings **Power off** shutting the device down. On battery, after either settings **Power off** or a double click on the power button, a single click on the power button powered the device back on. Re-checked after rebasing onto `main`, with commit `4358b3d`: `diag` parts, I2C and motion as above, 4134 mV charging on USB, voice turns, KEY2 cancelling a reply, and face-down sleep. Replies in Chinese do not show, as on every board: the font and the reply charset are Latin-1. The device was admitted by the gateway's allow settings, so the pairing-code flow, screen timeout and OTA are not verified; full checklist not completed |
| M5Stack StopWatch (SKU C152; ESP32-S3R8, chip revision v0.2; PCB revision not established) | CO5300 466×466 round AMOLED; CST820 touch; blue (TALK), yellow (CANCEL) and the M5PM1's red key | One ES8311 for the speaker and the MEMS microphone; AW8737A amplifier enabled through the M5IOE1 | M5IOE1 supply and reset sequence; M5PM1 cell and VIN voltage, active-low charge status and shutdown; percentage from measured curves | Experimental; [partial physical report](#m5stack-stopwatch-partial-physical-report) on one unit |
| LilyGO T-Display-S3 (SKU/Version H587; PCB revision 1.2) | ST7789 320×170 over 8-bit i80; BOOT and Button2 | No onboard audio | Battery divider; no fuel gauge; GPIO15 powers the panel rail, not device shutdown | Experimental; physical smoke check only (screen ready/replies, Wi-Fi, online pairing); full physical checklist not completed; hardware-verified status not claimed |
| Elecrow CrowPanel 2.1-inch HMI (ESP32-S3R8, 16 MB flash) | ST7701 480×480 RGB round panel; CST-family touch, rotary encoder, encoder button on PCF8574 | No onboard audio | USB power; screen timeout | Experimental; physical smoke check only (panel bring-up, brightness scale, Wi-Fi, online pairing, serial console); touch coordinates and encoder direction not physically verified |
| Elecrow CrowPanel 5.0-inch HMI (DIS07050H, ESP32-S3R8, 4 MB flash) | ILI6122/ILI5960 800×480 RGB panel; GT911 touch on I2C, INT not wired (polled) | No onboard audio | USB power; screen timeout | Experimental; boot smoke check only (panel initialization log, GT911 ID, Wi-Fi, online pairing); rendering, colours, brightness and touch coordinates not physically verified |
| ESP32-2432S028 CYD (Cheap Yellow Display), two-USB revision (micro-USB and USB-C); classic ESP32-WROOM-32, 4 MB flash, no PSRAM | ST7789 320×240 on SPI2; BOOT only (the XPT2046 touchscreen is not driven) | No microphone fitted; a PDM MEMS microphone on the 4-pin header (PDM clock GPIO 22, data GPIO 27, on I2S0's PDM-to-PCM converter) is driven by the profile. The SC8002B amplifier behind the speaker header plays three boot beeps through the chip's DAC | USB power; screen timeout | Experimental; contributor smoke test on a Guition ESP32-2432S028 (two-USB, ST7789) with an earlier build of the port, not this one: the display (that build drew in monochrome), DAC speaker output, and Wi-Fi and pairing set with `menuconfig`; touch was off and no microphone was fitted. This build runs on no board yet; full checklist not completed. The banded framebuffer (120 rows; the UI renders in bands) is checked only by host core tests that compare it with whole-panel rendering; colours, orientation, brightness, free heap beside the band, the boot beeps and the PDM microphone are not verified |
| FoloToy AI Passport (ESP32-C3, 8 MB flash, single core at 160 MHz, no PSRAM; PCB revision not marked) | ST7789P3 240×320 over SPI2, no touch, rendered in 60-row bands; three keys on one ADC ladder on GPIO 0 (up 0 mV, down about 300 mV, ok about 595 mV); one tap on ok records and a second sends, holding it 800 ms cancels; the settings chord cannot assemble on one ADC pin, so settings stay on the USB Serial/JTAG console | One ES8311 at 0x18 for the analog microphone (ADC at 30 dB) and the speaker on one duplex I2S port; the amplifier has no enable pin and stays on | CW2017 gauge at 0x63 on the same 100 kHz bus: 14-bit cell voltage and integer state of charge; the percentage falls back to the voltage curve; no software power-off | Experimental; [partial physical report](#folotoy-ai-passport-partial-physical-report) on one unit: boot and drivers, display, all three keys, complete voice turns with a spoken reply, Wi-Fi setup from the phone, pairing, a merged-image install and CW2017 readings; charge state, screen timeout, OTA and the full checklist not completed |

The LCD-1.54 `-EN` SKU uses the same hardware. The separate Touch-LCD-1.54 model adds a CST816 touchscreen, which the same profile drives. AMOLED-1.75C has its own firmware profile; its reset and audio clock pins differ from the 1.75 model. See [hardware and wiring](hardware.md) for connections and exact model names.

A [partial LCD-1.54 physical report](#waveshare-lcd-154-partial-physical-report) covers the Touch-LCD-1.54 SKU 33869 running the LCD-1.54 profile. It does not verify the separate non-touch SKUs.

CI builds and packages every profile: the PlatformIO profiles with PlatformIO, and the CrowPanel P4 with ESP-IDF 6.1.0 in a separate job. Releases include the CrowPanel P4 image from the next tagged release on; its bootloader sits at 0x2000, as the ESP32-P4 requires, so the merged image is still flashed at 0x0. The browser installer lists profiles included in the latest published release, so newly merged profiles may require a source build until the next release. Other chips, wiring, and unlisted hardware revisions are porting targets, not verified configurations.

The `ws-p4-touch-lcd-7b` profile is built and release-packaged by the dedicated ESP-IDF 6.1.0 P4 job.

## Waveshare ESP32-S31-Touch-LCD-4.3C partial physical report

One unit, owner-operated, on 2026-12-23, with the serial console on USB-C. Firmware changed during the day; each result names what it was seen on where that matters.

- **Board / revision:** ESP32-S31NRV16 rev v0.0, 16 MB flash, 16 MB PSRAM (`esptool`). SKU and PCB revision not established. A battery is fitted; the factory firmware reported its gauge set to 1000 mAh.
- **Firmware:** Hermes Gadget 0.7.0, `waveshare-esp32-s31-touch-lcd-4.3c`, local builds of this port on top of `5745de1` with ESP-IDF 6.1.1.
- **USB install and recovery:** Secure Boot and flash encryption are off. The factory flash was read first (16,777,216 bytes) and `esptool verify-flash` matched it against the chip. Restoring the factory image was not tried.
- **Boot / drivers:** 16 MB PSRAM at 200 MHz; the ST7262 panel, ES8389 (48 kHz), GT911 at 0x5D, PCF85063 (time invalid until set) and BQ27220 start. The recording buffer (5718 KB) fits.
- **Pairing and persistence:** Wi-Fi and pairing survived every reflash; the board is online about 6 seconds after power-on.
- **Display:** the first builds, with 20-row bounce buffers, slipped and showed horizontal glitches after a while (owner). With direct PSRAM scanout, 75 seconds of continuous redraws at 100% brightness under about 47,000 pings of 1400 bytes gave no `LCD underrun`, flush timeout or reset. A long run on that build, colours and brightness steps are not reported.
- **Touch:** with the picture staying in place, the owner reports that touches land accurately in the firmware's own screens. On the builds with the slipping picture they had landed off vertically. In a separate test program, one finger tap on each of 11 crosses missed by 12.4 px across and 10.3 px down on average (about 1.5 and 1.2 mm), 33 px at most; that includes finger placement.
- **Microphone / speaker:** the first builds crackled and recorded silence. With the settings in [hardware](hardware.md#waveshare-esp32-s31-touch-lcd-43c), the owner reports a clean, loud enough speaker and that Hermes understands speech. Three replies of 6 to 21 seconds played with no underruns. Interrupting a reply was not tried.
- **SD card:** a 16 GB card mounts and takes the log. It keeps the log through a hard reset with the fix in [#390](https://github.com/Adolanium/hermes-gadget-sdk/pull/390).
- **Power and battery:** runs from the battery alone, with unplugging and plugging in causing no restart. Drain 419 to 441 mA without USB at 25% brightness; with USB, from 210 mA charging at 25% to 92 mA of drain at 100% under load. The on-battery detection built from these numbers passes host tests but has not been watched on the board. No meter comparison or runtime measurement.
- **Not checked:** BOOT as TALK; the low battery alert; running without a battery; network loss and recovery; OTA and rollback; the two-hour session. The port stays **experimental**.

## ESP-SparkBot N32R8 USB boot smoke test (historical)

This report documents the earlier N32R8 identification and configuration. It is retained as historical evidence and does not verify the N16R8 profile.

- **Board / revision:** ESP-SparkBot with ESP32-S3-N32R8; chip revision v0.2, 32 MB GigaDevice flash in DIO mode at 80 MHz and 8 MB AP Memory octal PSRAM at 80 MHz. PCB revision not established. Tested on Windows over USB on 2026-11-30.
- **Firmware:** Hermes Gadget 0.6.0, local `esp-sparkbot` changes based on `2cc49a2`, built with ESP-IDF `v6.1.1-dirty`. App SHA-256: `ed69ac5d748839d15cc5774112edae24bc634ffed110964218d6ab42f6de523a`. App size 1,757,264 bytes in a 2,031,616-byte OTA slot; the 10% free-space check passes with 14% free.
- **USB install:** the merged image was written at 0x0 on COM5 using esptool 5.7.0; `Hash of data verified`. The image initializes NVS and OTA data for the new partition layout. A USB reset starts the application.
- **Boot / memory:** log reports `Hermes Gadget 0.6.0 on esp-sparkbot`, `SPI Flash Size : 32MB`, `Found 8MB PSRAM device` and `SPI SRAM memory test OK`; CPU runs at 240 MHz.
- **Drivers:** log reports `st7789 240x240 ready` and `codecs: speaker ready, microphones ready (es8311 analog)`. I2C diagnostics list 0x18 and 0x68. Microphone and speaker tasks exist; this establishes initialization, not audible playback or microphone capture quality.
- **Display:** the owner confirmed that the setup page is visible, with correct orientation and colors. Brightness steps, timeout and wake were not tested.
- **Console / setup:** USB Serial/JTAG responds to `status`, `diag` and `perf`. Status reports board `esp-sparkbot`, firmware `0.6.0`, screen `setup`, no configured Wi-Fi and no pairing. The setup access point's DHCP server starts at 192.168.4.1. The diagnostic crash state is `none`; no panic or watchdog reset appeared in the 35-second reset capture.
- **Not verified:** display brightness, timeout and wake; BOOT input; microphone signal and speaker playback; Wi-Fi setup completion; a real Hermes gateway, pairing, voice turns and persistence; network recovery, OTA, rollback and a two-hour session. Capacitive touch, camera, IMU and battery controls are not implemented. The port stays experimental.

## Waveshare P4 7B initial bring-up

- **Board / revision:** Waveshare ESP32-P4-WIFI6-Touch-LCD-7B, SKU 32510; live probe identified ESP32-P4 rev v3.2, 32 MiB NOR flash, and firmware detected 32 MiB PSRAM.
- **Firmware:** Hermes Gadget 0.3.0 candidate built with ESP-IDF 6.1.0 for `ws-p4-touch-lcd-7b`; app image SHA-256 `c94ca7c104d57fd3c11d34d15a1dcffec1a4307119e53f19a23593c3b9ef9142`.
- **Boot smoke test:** serial logs confirmed C6 ESP-Hosted initialization, EK79007 1024×600 DSI initialization, GT911 detection at 0x5D, ES8311 and ES7210 codec-handle initialization, and the gadget reaching “device ready”. A later candidate corrected the upside-down panel with a software 180° X/Y framebuffer transform; the owner confirmed the image was upright.
- **Not verified at initial bring-up:** touch input/coordinates, microphone capture, audible speaker output, Wi-Fi association, gateway pairing, OTA and the full physical checklist. The separate C6 firmware was not reflashed.

## Waveshare P4 7B camera and online smoke test

- **Hardware:** Waveshare ESP32-P4-WIFI6-Touch-LCD-7B, SKU 32510, with an OV5647 module attached (owner-confirmed).
- **Firmware candidate:** `91a9cec-ws7bcam2`, built with ESP-IDF 6.1.0; app image SHA-256 `864b369b7b03b25cd423e444c7bf83a9d1f64b9b1f696aa67698b31c7f949862`, 1,819,600 bytes. This was a development candidate, not a published release.
- **Clean PR source build:** the upstream-based board branch built successfully with ESP-IDF 6.1.0. `hermes_gadget.bin` is 1,885,424 bytes (SHA-256 `46d19d29650319cb398daf0bee3a3cb705da32519e703dbabb13f37da7e39fd4`); the smallest OTA app partition is 1,984 KiB with 7% free. This clean build was not reflashed; the live hardware results below refer to the candidate above.
- **Flash scope:** app partition only at `0x20000`; bootloader, partition table and NVS were not written.
- **Online state:** settled device status reported `phase=online`, `screen=ready`, and `network=True`; the gateway listed the device online.
- **Camera:** two device `camera.capture` calls returned bounded RGB565 results. In the integrated development test, the plugin's saver saved the latest result as a valid 640×512 PNG, 238,434 bytes, under lowercase `~/.hermes/gadgetpix/`. File mode was `0600` and PNG chunk CRCs passed. Image content and quality were not visually reviewed.
- **Still unverified:** touch input/coordinates, actual microphone capture, audible speaker output, OTA, Wi-Fi loss/recovery and the full physical checklist.

## Waveshare LCD-1.54 partial physical report

- **Board / revision:** owner-identified Waveshare ESP32-S3-Touch-LCD-1.54, SKU 33869. PCB revision not established. USB discovery reported ESP32-S3 (QFN56) revision v0.2, 16 MB flash and 8 MB embedded PSRAM. This report predates touchscreen support.
- **Firmware:** local version 0.2.0 with the opt-in battery-estimate patch, built with ESP-IDF 6.1.0 using `esp32s3-lcd-154`; not a published release. The installed application SHA-256 is `38c40ee787633aad3056385ec66ea84839cef4dacbea8a3a72bfc89c556591a1`.
- **Host / Hermes:** USB installation from Linux. The live Hermes version was not independently recorded; gateway configuration was not changed.
- **Supply / battery:** USB during installation. The owner confirmed a battery was physically connected and reported its package label verbatim: `SKU 33228 3.7V 1000mA MX1.25 2P 50mm`. Capacity and chemistry were not independently established; the label's `1000mA` is not treated as a measured capacity.
- **USB install / recovery:** Secure Boot and flash encryption were disabled. Two fresh full 16 MiB flash reads matched byte-for-byte and by SHA-256; the installed partition table matched the build before upload. The PlatformIO upload passed write verification, and a separate application readback verification matched. Backup restoration was not attempted.
- **Identity / settings / pairing:** the original device identity, name, gateway setting and all pre-existing logical NVS values were preserved. NVS was not byte-identical after boot: the firmware added the saved-network migration entry `wifi_nets`. The device reconnected online and paired. `battery_estimate=liion` and `battery_display=percentage` were read back after a hardware reset.
- **Display / audio:** boot logs reported ST7789, ES7210 and ES8311 initialization. The owner confirmed the physical header percentage was visible and a short real spoken question and spoken reply worked. This is owner-reported physical evidence, not a simulator result or an independent screen/audio measurement.
- **Power / estimate limitations:** activation followed the owner's fitted-battery confirmation. One raw reading was 4131 mV with charging false, which maps to 92% using the linear estimate; raw telemetry still omitted battery percentage, presence and external-power state. The owner subsequently observed green 100% with USB connected and an immediate 88% after unplugging. This is consistent with a voltage estimate changing with charging/load conditions, not evidence that 12% of stored energy was lost. No simultaneous meter measurements, calibrated state-of-charge accuracy or charge-completion claim is established.
- **Network / serial:** normal boot and restart reconnection were observed. Early status could show no network before startup settled. One post-reset console query timed out; subsequent startup capture and console synchronization succeeded. Forced Wi-Fi/gateway loss and recovery were not exercised.
- **Later check, touch and PWR:** on the same unit, with firmware from the change that added them, holding the screen recorded voice turns and a swipe down cancelled; a short PWR press turned the screen off and on, and holding PWR on battery powered the board off. Owner-reported; tap coordinates were not checked.
- **Untested checklist items:** exact PCB revision; meter comparison and charging accuracy; controlled battery-versus-USB operation and runtime; full display/color/button checks; individual microphones, audio interruption and distortion measurements; screen timeout, sleep and shutdown; phone setup; hostile/unapproved pairing; OTA/rollback; backup restoration; and a two-hour stability session.

The port stays experimental. This report covers a bounded feature smoke check, not the complete physical checklist or battery calibration.

## CrowPanel Advanced P4 partial physical test record

This record describes the pre-port hardware test on one Elecrow V1.1 unit. It does **not** validate the current upstream-based port branch, which has only been host-tested and built, not flashed. The official [Elecrow product page](https://www.elecrow.com/crowpanel-advanced-10-1inch-esp32-p4-hmi-ai-display-1024x600-ips-touch-screen-wifi-6.html) specifies 1024×600; older notes saying 1280×800 were incorrect.

```text
Model / PCB revision: Elecrow CrowPanel Advanced 10.1-inch ESP32-P4 V1.1; finer PCB revision not recorded. Owner confirmed IC5 and IC6 shown on the schematic are not populated on this unit.
Firmware version / commit: Prior port-branch build ID d7c7fe9-stc8-register-list, based on source commit prefix d7c7fe9; ESP-IDF 5.5.4. This is not a build of the current upstream-based port. App-only image at 0x20000; SHA-256 51b5be8a8ebe4f933a56ff5c4ce07f9f36f4762401224c8a2ab5ca8d71882f96; readback was reported verified. Gateway reported the build ID; an on-screen ID confirmation was not recorded.
Hermes version / host OS: Test-time Hermes version not recorded. Test notes identify a Linux/Manjaro host; no private hostname, address, or path is included here.
Flash / PSRAM: Elecrow specification and profile: 16 MB flash and 32 MB PSRAM. A physical boot memory report was not preserved.
Power supply / battery / peripherals: USB-C and a single-cell battery on J3 were used in different tests. Cell make and capacity were not recorded. Built-in 1024×600 display, GT911 touch, PDM microphone, speaker output and ESP32-C6 Wi-Fi companion.
USB install and recovery: App-only flash at 0x20000 with readback verification; bootloader, partition table and NVS were not flashed in these updates. A rollback image was retained, but physical rollback and full-flash recovery were not tested.
Pairing and persistence: Device was paired and appeared online at the Gateway after Wi-Fi setup. Identity persistence across reboot/update and refusal of an unapproved device were not formally tested.
Display / buttons / touch: Owner confirmed display and touch operation during bring-up. The official resolution is 1024×600. Full-screen touch accuracy, color calibration and all physical buttons were not recorded as checklist tests.
Microphone / speaker / interruption: Normal speech submissions worked, as reported by the owner. A speaker tone was physically heard; the owner later reported a reply played without breakup and said playback was perfect. The PDM reader produced about 50 blocks/s with no read errors in a diagnostic run, but that software rate alone is not acoustic proof. No calibrated acoustic measurement or full interrupt/cancel checklist was recorded.
Network loss and recovery: Wi-Fi and Gateway pairing were established. Deliberate Wi-Fi/Gateway loss and recovery, phone setup failure/cancellation/expiry, and reachability of the temporary setup page were not tested. One earlier reply cutoff was not diagnosed; later playback was reported normal.
Power and battery: The STC8 readings are not calibrated state-of-charge measurements. With USB connected, the display reported 4218 mV / 100% while a meter at the cell terminals read 4.114 V; after unplugging, the display reported 3779 mV / 39%, without a simultaneous cell-terminal reading. A separate live sample reported 4093 mV, ADC 2945 mV, 84%, fully_charged and charging=false; USB state was not recorded. With USB and no battery, the user measured J3 at 3.29 V and the R187/R188 junction at 3.32 V; these are open-node readings. With battery attached and USB disconnected, board power off, the user measured 4.07 V at the cell and 2.92 V at the divider junction. J13 measured 3.29 V only when the board was on. During a later USB/battery observation the charge LED changed briefly from red to green; cell terminals read 4.10 V. The user reported an 85.3 mV differential from board-side J3 positive to cell positive at the same time, with 0.3 mV between J3 negative and J13 ground. This is consistent with current flowing toward the cell in the stated probe orientation, but it does not quantify current; the user considered it sufficient for now. At 100% brightness, battery-only Wi-Fi startup powered the screen down; a separate 50% test rebooted as Wi-Fi connected, with reported cell voltage about 4.11 V to 4.08 V and J13 about 3.29 V to 3.28 V. Cause and reset reason remain unknown. A 1 F capacitor was suggested but not tested; compatibility and electrical limits have not been reviewed.
OTA / rollback: OTA, settings persistence through OTA and physical rollback were not tested.
Two-hour session: Not run.
Failed or untested steps: Battery-only Wi-Fi startup powerdown/reboot cause remains unknown; no calibrated battery estimate or measured charge-current magnitude; no full touch/button/color test; no deliberate network recovery; no OTA/rollback; no two-hour stability run.
Sanitized logs and diagnostics: No sanitized diag report or log bundle is attached.
```

The port remains experimental. The partial physical observations above belong to the prior firmware and must not be read as validation of this upstream port.

## M5Stack Tab5 partial physical report

One unit, owner-operated, on 2026-12-11. Wi-Fi was set up and the device paired over the USB console; the owner held the screen to talk and read the replies.

- **Model / PCB revision:** M5Stack Tab5; the sticker on the back names the ST7121 glass. The PCB revision was not checked (the board was not opened). ESP32-P4 rev v1.3 (`esptool chip-id`), 16 MB flash, 32 MB PSRAM. The C6's esp_hosted firmware is the one it shipped with; the boot log called it an older version, and it worked with this host (esp_hosted 2.12).
- **Firmware version / commit:** Hermes Gadget 0.7.0, `m5stack-tab5` profile, built with `idf.py` on ESP-IDF 6.1.1; app image at `0x20000` with the profile's bootloader and partition table. The results above are from commit `8870edc` of the porting branch ([toluen-kodekrets/hermes-gadget-sdk `test-builds/owner-units`](https://github.com/toluen-kodekrets/hermes-gadget-sdk/tree/test-builds/owner-units)), which differs from this PR's `a9b0a0b` only in a code comment, `board.json` metadata and #368's retry when Wi-Fi setup closes. On 2026-12-12 the unit ran commit `e7122eb` of that branch (adds a local top-bar clock and the P4-86 microphone change) and booted, paired and handled voice turns. This PR's later commits (`3ff0e9b`, `cd3b1e8`, the Wi-Fi guard for a failed expander) were built but not run on the board.
- **Hermes version / host OS:** Hermes Agent 1.0.2 on Debian 13 (Linux container), Gadget plugin from this repository's `main` on 2026-12-11.
- **Power supply / battery / peripherals:** USB-C from a Windows PC; no battery fitted; nothing on the expansion ports.
- **USB install and recovery:** the factory flash was read first (16,777,216 bytes, checked by SHA-256 after copying). The first image stopped at boot with a store access fault in `ledc_hal_clear_left_off_fade_param`; with the on/off backlight it boots every time. Restoring the factory image was not needed and not tried.
- **Pairing and persistence:** the setup network `Hermes-XXXX` started (boot log: softap started, DHCP server on 192.168.4.1) with the setup-network MAC fix this branch builds on; Wi-Fi itself was entered over the USB console (`wifi add`, `wifi join`) and phone setup was not used. The pairing code shown on the device was approved with `hermes pairing approve gadget`; the device reconnected as paired after resets.
- **Display / buttons / touch:** the screen is upright and readable, colours look right. Holding the screen records and releasing sends; swipe-down cancel and tap coordinates were not checked one by one. No buttons are read by this profile.
- **Microphone / speaker / interruption:** voice turns were transcribed (Norwegian). Recordings were clean: no clipping, the noise floor well below speech, a little more low-frequency energy than speech needs. The speaker was not heard on the first reply, before the Hermes host had a working text-to-speech provider; once that was fixed, the owner confirmed that the screen, touch, microphones and speaker all work. Interrupting a reply was not tried.
- **Network loss and recovery:** not tested.
- **Power and battery:** not implemented in this port.
- **OTA / rollback:** not tested.
- **Two-hour session:** not run.
- **Failed or untested steps:** swipe-down cancel, phone setup, network recovery, the microSD slot, the RX8130 clock, OTA, the two-hour session, and the `m5stack-tab5-rev3` profile on a rev 3.x chip. The BMI270 is off. The port stays **experimental**.
- **Sanitized logs and diagnostics:** no `diag` report attached yet. Boot log lines from the working image: `st7121-dsi 720x1280 DSI ready (lanes 2 @ 965 Mbps, DPI 70 MHz, DMA2D copy)`, `codecs: speaker ready, microphones ready (es7210)`, `online (paired)`.

## Waveshare ESP32-P4-86-Panel partial physical report

One unit, owner-operated, on 2026-12-11. Installed and set up over the CH343 USB-UART; the owner used it for voice turns and sent a photograph of the screen.

- **Model / PCB revision:** Waveshare ESP32-P4-86-Panel. The base board variant and PCB revision were not checked (the panel was not opened). ESP32-P4 rev v1.3 (`esptool flash-id`), 32 MB flash (manufacturer 0xC8, device 0x4019), 32 MB PSRAM. The panel reads ID `38 21 1F`. The C6 runs the firmware it shipped with.
- **Firmware version / commit:** Hermes Gadget 0.7.0, `ws-p4-86-panel` profile, built with `idf.py` on ESP-IDF 6.1.1; app image at `0x20000` with the profile's bootloader and partition table. Display, touch, Wi-Fi, pairing and voice turns were checked with commit `4cb948d` of the porting branch ([toluen-kodekrets/hermes-gadget-sdk `test-builds/owner-units`](https://github.com/toluen-kodekrets/hermes-gadget-sdk/tree/test-builds/owner-units)); the microphone measurements and the final voice turns with `e7122eb` of that branch, which has the same P4-86 board settings, panel start-up table and microphone code as this PR's `26c1723`; it differs in a local top-bar clock, comments, the board-only `#if` guards around the DSI and touch drivers, and #368's retry when Wi-Fi setup closes. The later documentation-only commits were not flashed.
- **Hermes version / host OS:** Hermes Agent 1.0.2 on Debian 13 (Linux container), Gadget plugin from this repository's `main` on 2026-12-11.
- **Power supply / battery / peripherals:** USB-C from a Windows PC on the USB TO UART port; nothing else connected.
- **USB install and recovery:** the factory flash was read first (33,554,432 bytes, checked by SHA-256 after copying). Every image booted; the boot log shows the panel, `codecs: speaker ready, microphones ready (es7210)`, `GT911 ready at 0x5d, 720x720` and the C6 coming up. Restoring the factory image was not needed and not tried.
- **Pairing and persistence:** the setup network started (boot log: softap started, DHCP server on 192.168.4.1); Wi-Fi was entered over the UART console (`wifi add`, `wifi join`), not through phone setup. The pairing code was approved with `hermes pairing approve gadget`; the device came back paired after each of several resets and reflashes.
- **Display / buttons / touch:** with the start-up table sent in video mode the backlight came on and the panel stayed black; in command mode it shows the picture. With the core's default `LcdConfig` orientation flags the picture was mirrored left to right; with them off it is upright and correct (owner's photograph). Holding the screen records. Swipe-down cancel and tap coordinates were not checked one by one. The side BOOT key is not read.
- **Microphone / speaker / interruption:** nine voice turns in a row were transcribed and answered, and the owner heard the spoken replies and asked for them louder; `set volume 100` raised it. The owner confirmed that the screen, touch, microphones and speaker all work. Speech was often misheard at first, while an M5Stack Tab5 on the same server and STT model (Groq Whisper large-v3, Norwegian) heard it well. Both boards recorded the same pink noise from a PC speaker about 50 cm away; normalised at 0.5–2 kHz, the panel's front microphones were 6–11 dB short at 2–4 kHz and about 9 dB heavy at 250–500 Hz, the average of the two deepened the dip to −14.5 dB at 3–4 kHz, and the codec setup matched Waveshare's 4B BSP. The profile now records the microphone in R M N M slot 3 alone through two fixed peaking EQs (−10 dB at 300 Hz, +10 dB at 3 kHz); the same noise then came out within 2.5 dB of the Tab5 in every band from 125 Hz to 11 kHz. Spoken side by side afterwards, five phrases gave identical transcripts on both boards (three right; in the other two both boards made the same mistake on one word). A reply played with `playback ended: 0 underruns, 0 ms in total; 124800 B played, 0 B dropped`. Interrupting a reply was not tried. After playback the log shows `i2s_channel_disable(1516): the channel has not been enabled yet`, with no effect on audio seen.
- **Network loss and recovery:** not tested.
- **Power and battery:** no battery; not applicable.
- **OTA / rollback:** not tested.
- **Two-hour session:** not run.
- **Failed or untested steps:** swipe-down cancel, phone setup, network recovery, OTA, the two-hour session, the microSD slot, and the base board's relays, RS485 and Ethernet (not supported by this profile). The port stays **experimental**.
- **Sanitized logs and diagnostics:** no `diag` report attached yet; the log lines above are from the UART console.

## Waveshare P4 Touch-LCD-3.4C partial physical report

- **Board / revision:** Waveshare ESP32-P4-WIFI6-Touch-LCD-3.4C, SKU 31523. ESP32-P4 rev v1.3, 16 MB flash (QIO, 80 MHz) and 32 MB PSRAM (HEX, 200 MHz). PCB revision not marked. No battery connector; USB-C power only.
- **Firmware:** local build `0.2.0-ws34c-usbconsole`, ESP-IDF 5.5.4, built with `idf.py` from the `ws-p4-touch-lcd-3.4c` board profile; not a published release. App-only image at `0x20000`, SHA-256 `34fcec816590ce6cea6254dc19179e3a62b2b3d7e5a01f2893794a5f5189cfa6`. The board profile is not merged yet; this report describes the working tree that produced the image.
- **Host / Hermes:** Linux. The live Hermes version was not recorded; gateway configuration was not changed.
- **Display:** boot logs reported `jd9365-dsi`. The owner confirmed the panel renders: Waveshare's own color-bar example drew hardware color bars, and the Hermes Gadget UI then drew correctly. A central streak instead of a full image appeared on builds that had reverted to the CrowPanel EK79007 driver; restoring the JD9365 path fixed it.
- **Touch:** GT911 detected on I2C. Coordinates and orientation not verified.
- **Audio:** ES8311 and ES7210 start. Microphone capture, speaker playback and levels not verified.
- **Wi-Fi / C6:** the ESP32-C6 companion carries Wi-Fi over 4-bit SDIO. With a working C6 image the boot log reports `Identified slave [esp32c6]` and `Base transport is set-up`; the owner confirmed the device joined the network and reached the normal Gadget UI.
- **Pairing and persistence:** paired. Reconnect after restart confirmed by the owner; identity and pairing survived.
- **Factory reset:** confirmed by the owner.
- **Long run:** a one-hour run confirmed by the owner.
- **Untested:** touch coordinates and orientation; microphone capture and level; speaker playback; deliberate network loss and recovery; OTA and rollback; the two-hour session; the full checklist.
- **Not implemented:** battery telemetry and software shutdown (no battery on this board).

### Getting the C6 working on this board

The C6 companion does not ship with an esp_hosted slave image this host can talk to, and the host's `g_wifi.begin()` gives up after about 10 s, leaving the gadget offline. Every step below was needed before Wi-Fi came up, and each one is its own trap.

1. **Flash a C6 slave image.** The image that worked was `network_adapter.bin` from the CrowPanel C6 firmware package (V2.12.3). The slave image already on the board did not work.
2. **The C6 is programmed over its own UART, not the P4's USB-JTAG.** On this board that is the SH1.0 header (J4). Wire a USB-UART bridge to it and flash with esptool. This UART is a separate physical link from the P4↔C6 hosted SDIO link used in normal operation, so it can be unplugged afterwards without affecting Wi-Fi.
3. **C6 reset is P4 GPIO54, not GPIO32.** The schematic routes C6 `CHIP_PU` to P4 GPIO54. An earlier configuration pulsed GPIO32, which resets nothing on this board. `CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=54`, active high.
4. **SDIO lane mapping.** P4 side: CMD 19, CLK 18, D0 14, D1 15, D2 16, D3 17. C6 side: D0..D3 are GPIO20..23. 4-bit bus at 40 MHz.
5. **`g_wifi.begin(g_storage)` must actually run.** It was found commented out in the test tree, so Wi-Fi never started even with a good C6 image. Check it before blaming the C6.
6. **The console is on the P4 USB Serial/JTAG, not UART0.** The board profile defaulted to `CONFIG_ESP_CONSOLE_UART_DEFAULT`, so console commands typed over the connected USB-JTAG never reached the app and every `set`/`get` looked ignored. Set `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` in the board's `sdkconfig.defaults`.
7. **Non-interactive `idf_monitor` needs `--eol CRLF`.** The USB Serial/JTAG REPL expects CRLF; with the default LF the monitor reports `Unknown command` for every line.
8. **Silicon revision.** This unit is rev v1.3. `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y` with `CONFIG_ESP32P4_REV_MIN_100=y` and `CONFIG_ESP32P4_REV_MAX_FULL=199` keeps the bootloader and esptool revision check happy.
9. **Flash the app only.** `esptool write_flash 0x20000 hermes_gadget.bin` preserves the bootloader, partition table and NVS, so Wi-Fi settings and pairing survive an app update.

The port stays experimental.

## Waveshare 1.85C V2 partial physical report

- **Board:** PCB Rev2.0 speaker-box version with ESP32-S3, 16 MB flash and 8 MB PSRAM, powered over USB.
- **Firmware:** `fb8f81e`, built with ESP-IDF 6.1 and tested on 2026-10-07 after an app-only update to `ota_0` on the same board.
- **Earlier firmware:** combined builds of this port's branch up to `edcbd66`. All of them had the SPI flush-timeout change for every `SpiDisplay` panel. The later ones also had the round settings target. The network tests used the branch's own mapped-IPv4 provisioning guard, which main's `ipv4_of` replaces.
- **Confirmed on `fb8f81e`:** a readable, upright display; touch and brightness; the local test tone; a spoken question with an audible Hermes reply; and swipe-down cancel during a reply. Playback stopped, and the next reply played.
- **Earlier results:** the combined builds passed display, touch, brightness, microphone level, test tone, Wi-Fi setup, WSS, pairing and spoken reply checks.
- **Updates:** Wi-Fi and pairing survived the app-only update to `fb8f81e`. The NVS Wi-Fi, server and device-key entries did not change, and the device reconnected online and paired without setup. Earlier app-only updates passed readback verification with byte-identical NVS and the same paired identity.
- **Earlier power cycle:** on the combined builds, after USB was unplugged and plugged back in, the device reconnected without Wi-Fi setup or re-pairing. This does not test losing Wi-Fi while powered.
- **Not verified:** battery operation, OTA and rollback, long-run stability, interrupting touch or audio, recovery from injected faults, Wi-Fi loss while powered, each microphone on its own, and touch accuracy across the whole screen.
- **Not implemented:** software echo cancellation, battery telemetry and software shutdown.

The port stays experimental.

## Waveshare AMOLED-1.75C physical report

- **Board:** Waveshare ESP32-S3-Touch-AMOLED-1.75C, SKU 33691 (enclosed model). The PCB revision is not marked on the board or the case. ESP32-S3 (QFN56) revision v0.2, eFuse block v1.4; 32 MB GigaDevice flash in DIO at 80 MHz; 8 MB octal PSRAM (AP Memory, 64 Mbit, generation 3). A 500 mAh Li-ion cell; USB from a laptop and a USB-C charger.
- **Firmware:** [`30f8bc0`](https://github.com/tozes/hermes-gadget-sdk/commit/30f8bc061db8ff0c39c9a5191213eb660210ef5f) on `tozes/hermes-gadget-sdk`, a branch based on `main` (`a321be5`) that also carried other changes for this board, built with ESP-IDF 6.1.0; tested 2026-10-08 to 2026-10-09. Among them were the fixes for two bugs that made OTA and recovery from a lost network fail on this board, since merged as [#104](https://github.com/Adolanium/hermes-gadget-sdk/pull/104) and [#105](https://github.com/Adolanium/hermes-gadget-sdk/pull/105) (see below).
- **Hermes:** Hermes Agent v0.21.6+199.g1744a19 on Fedora 44, over WSS.
- **USB install and recovery:** installed with `pio run -e esp32s3-touch-amoled-175c -t upload`. esptool verified every write. Wi-Fi, pairing and the server setting survived, since the settings partition is not erased. The device booted, upright with correct colours, and reconnected without setup.
- **Pairing and persistence:** the identity and pairing survived every reboot, the OTA updates, the USB install and a rollback. An unapproved device could not issue actions (checked before this unit was paired).
- **Display, buttons and touch:** display, touch, BOOT as TALK, swipe-down cancel and the settings hold work. Holding PWR turns the board off through the AXP2101.
- **Microphone, speaker and interruption:** spoken questions were transcribed and answered with complete spoken replies. Cancelling a recording, interrupting a reply, volume, brightness and the hardware checks behaved as expected, with no distortion.
- **Network loss and recovery:**
  - Wi-Fi was lost by covering the board, at −85 to −91 dBm, and by carrying a phone hotspot out of range. The gateway was also restarted. With the branch's WebSocket fix the device recovered each time without a reset.
  - **Before [#105](https://github.com/Adolanium/hermes-gadget-sdk/pull/105), `main` froze after a Wi-Fi loss** until a hard reset, because the WebSocket close blocked the app task.
  - Phone setup worked with valid and wrong passwords, cancellation and the ten-minute expiry, and fell back to the previous network. The setup page was not reachable from the station address. USB setup worked after phone setup closed.
- **Power and battery:** battery voltage, percentage, charging and USB power are reported. From empty, charging took 2.5 h to "charge done"; the AXP2101's charge limit reads 200 mA. Screen-timeout dimming and Power off from the settings menu work. USB and battery operation were checked separately.
- **OTA and rollback:**
  - With the branch's board-tag fix, 11 updates over Wi-Fi installed and were kept, with settings intact.
  - An image that never reaches Hermes rolled back to the previous firmware when its 5-minute probation expired, and the device came back online and paired.
  - **Before [#104](https://github.com/Adolanium/hermes-gadget-sdk/pull/104), `main` refused every OTA image** ("the image is for , not this board").
- **Two-hour session:** in use from the evening of 2026-10-08 to the afternoon of 2026-10-09, with repeated voice turns, reconnects and updates. On the final build, with both fixes, there were no resets, freezes or audio failures.
- **Not verified:** the PCB revision; touch accuracy across the whole screen; each microphone on its own.
- **Logs:** a sanitized `diag` report and the serial logs of the USB install and the rollback are attached to the pull request.

Both fixes are in `main`. The port stays experimental: the PCB revision is not marked, and the tested firmware was a working branch rather than a build of `main`.

## Waveshare AMOLED-2.06 partial physical report

- **Board:** Waveshare ESP32-S3-Touch-AMOLED-2.06 in its watch case, with a 400 mAh Li-ion cell fitted; the PCB revision was not recorded. ESP32-S3 revision v0.2, eFuse block v1.4; 32 MB GigaDevice flash (DIO, 80 MHz); 8 MB octal PSRAM (AP Memory, generation 3). The vibration motor footprint is not populated on this unit. Powered over USB from the Hermes host for the whole test.
- **Firmware:** [`567cae2`](https://github.com/Geofresh/hermes-gadget-sdk/commit/567cae2) on `Geofresh/hermes-gadget-sdk`, the branch of this pull request, based on `main` (`3a24180`); built with ESP-IDF 6.1.0 and tested on 2026-10-14. Earlier builds of the same branch found the three defects below.
- **Hermes:** Hermes Agent v0.21.5+7527.g4787e4d on Fedora 43, over a plain WebSocket on the local network (not WSS).
- **USB install:** installed with `pio run -e esp32s3-touch-amoled-206 -t upload`; esptool verified every write. The unit had been running other firmware with a larger settings partition; its Wi-Fi, server and pairing entries were still read after the install, and it came up online and paired without setup. Reflashed about ten times during the test with the same result.
- **Display:** upright, not mirrored, correct colours. Found and fixed during the test:
  - Green noise strips along the top and bottom edges: the rows above and below the 486-row window were never written (blanked at start-up since the earlier branch revision [`af3ead6`](https://github.com/Geofresh/hermes-gadget-sdk/commit/af3ead614a7e642fee5ba84a0758cf8952f38353)).
  - The status row's title and link label were clipped by the rounded corners. A test grid over the whole panel showed all 410×502 pixels lit, with corners of about 100 px radius; `corner_inset` is now 64.
- **Touch and buttons:** holding the screen records, a swipe down cancels a recording and stops a playing reply, BOOT records, a short PWR press turns the screen off and on, and a touch or BOOT wakes it. Settings open and close by holding the title bar. Found and fixed during the test: the FT3168 dozes after a few idle seconds. It then refused most reads, and polled every 20 ms an idle watch logged hundreds of I2C errors a minute. It also reports the touch that wakes it with one short INT pulse, so the first tap after a pause was lost. Reads now follow INT's falling edge (`567cae2`): no touch errors in 6 minutes of use and idle, and the first tap after 1.5 to 2 minutes idle registered every time.
- **Microphone, speaker and interruption:** spoken questions were transcribed and answered with complete spoken replies. Tap mode heard speech at a normal speaking volume with the profile's 30 dB gain and 200 RMS floor; with the default floor of 500, it had treated speech as silence. `playback ended:` lines after replies: `0 underruns`; `1 underruns, 32 ms in total, longest 32 ms`.
- **Diagnostics:** `hermes-gadget diag` listed `0x18` (ES8311), `0x34` (AXP2101), `0x40` (ES7210), `0x51` (PCF85063) and `0x6b` (QMI8658). `0x38` (FT3168) did not answer: the scan ran while the touch chip was dozing.
- **Logged on every recording start, not fixed here:** `i2s_channel_disable(1516): the channel has not been enabled yet`, from esp_codec_dev 1.5.11, which disables the receive channel before reconfiguring it without checking that it runs. Any board that powers its ES7210 down between recordings triggers it; recording works.
- **Not verified:** network loss and recovery, phone setup, OTA and rollback, battery operation and charging, screen timeout and dimming, light sleep while dozing on battery, touch accuracy across the whole screen, volume and brightness steps, the settings hardware checks, each microphone on its own, a two-hour session.

After this report, review disabled light sleep for this board. Its FT3168 interrupt is not configured as a CPU wake source, so a report can expire while the CPU sleeps. Light sleep needs GPIO wake support and a physical battery wake test before it can be enabled. Review also made display initialization fail when margin clearing fails or times out, so drawing cannot overwrite a pending DMA transfer. These follow-ups were not tested on the physical board. The port stays experimental.

## Waveshare AMOLED-2.06 light sleep report

- **Board:** a Waveshare ESP32-S3-Touch-AMOLED-2.06 in its watch case, on its own cell. The PCB revision was not recorded.
- **Firmware:** branch `light-sleep-206` on `BrOrlandi/hermes-gadget-sdk`, at [`1134c76`](https://github.com/BrOrlandi/hermes-gadget-sdk/commit/1134c76), the commit this change was rebased from, built with ESP-IDF 6.1.0 through PlatformIO. Fixes from review came after it and were not run on the watch: the CYD build guard, re-arming the wake when `touch_wake` changes during a doze, and keeping the touch INT on its edge interrupt while a Wi-Fi join attempt holds the chip awake during a doze.
- **Waking:** with the screen dark on battery, a tap on the screen, BOOT and a short PWR press each lit it.
- **Sleep share:** about 75% of the doze time was spent in light sleep. The remaining wake-ups, about 14 a second, came from Wi-Fi beacons under the `MIN_MODEM` power save.
- **Use:** the owner wore it for several days with this firmware. Recordings, replies and the connection to Hermes behaved as before; light sleep only runs while the screen is dark, on battery and idle.
- **Not measured:** battery life before and after the change. The [battery report](#waveshare-amoled-206-battery-report) measures it after the change only.

## Waveshare AMOLED-2.06 battery report

- **Board:** a Waveshare ESP32-S3-Touch-AMOLED-2.06 in its watch case. The PCB revision was not recorded. Cell capacity: not measured; Waveshare recommends 400 mAh.
- **Firmware:** local branch `dev-206-next` at `ee57539` (`main` at `8926811` plus local commits), with light sleep and Wi-Fi power save `WIFI_PS_MIN_MODEM`; the AXP2101 gauge gave the percentage.
- **Log:** `battery_log` on the Hermes host, a row every 30 s with no gaps (the longest step was 37 s).
- **Discharge:** unplugged at full on 2026-11-02 at 03:49:16 (-03:00), 4126 mV on the first reading and 4155 mV half a minute later. The watch browned out at 12:03:02, at 3038 mV: 8 h 14 min. Light use, the screen dark most of the time, light sleep on, Wi-Fi power save `WIFI_PS_MIN_MODEM`. The load was light and steady, so the share of the time left stands for the charge left. `kAmoled206Points` in `firmware/drivers/battery_curve.hpp` comes from this run. Its 100% point is the first reading after unplugging, 4126 mV, so a full cell shows 100 right after unplugging.
- **What the AXP2101 gauge showed over the run:** 25% with 42% of the time left, 15% (the low battery alert) with 2 h 14 min left, and 0% 11 minutes before shutdown, at 3209 mV.
- **Replayed through the new curve** (host test, `firmware/tests/test_battery_curve.cpp`): within 2 points of the time left on average. It shows 100 right after unplugging and for the first 19 minutes, up to 4 points above the time left, then 43 with 42% left; it reaches 15 with 74 minutes left and 0 under two minutes before shutdown. A minute-long load dip at about 41% left reads 6 to 8 points low for the next 45 minutes, because the shown percent never rises on battery.
- **Charge, from the brown-out:** plugged in at 12:19:29 at 3379 mV, the AXP2101 reported charge done at 13:09:49: 50 minutes. The voltage reached 4180 mV after 23 minutes, 45% of the charge time, and stayed there, so the voltage says nothing about the charge in the second half. The percent while charging stays the gauge's, which rose to 88 before charge done showed 100.
- **Not measured:** a heavier load (screen on, long conversations) reads lower on the same curve; a second discharge to check the curve against a run it wasn't taken from.

## Waveshare AMOLED-2.06 Wi-Fi max modem sleep report

- **Board:** the same Waveshare ESP32-S3-Touch-AMOLED-2.06 as the light sleep report, on its own cell.
- **Firmware:** `main` at [`a483c88`](https://github.com/Adolanium/hermes-gadget-sdk/commit/a483c88) with the first commit of this change for the switching check and the first discharge. `main` at [`5fbbc77`](https://github.com/Adolanium/hermes-gadget-sdk/commit/5fbbc77) with both commits (the `wifi_deep_sleep` setting included) for the setting checks and the later discharges. Both images carry a local commit that only logs the battery at the start and end of each doze. Built with ESP-IDF 6.1.0 through PlatformIO.
- **Switching:** unplugged with the screen dark, the log showed `power save: max modem` 2.6 s after the doze began. Plugging back in 523 s later ended the doze and showed `min modem`, then `off` at the next 5 s battery check. That doze spent 77% of its time in light sleep, with 7,415 wake-ups (about 14 a second): no fewer wake-ups than under minimum modem sleep in the light sleep report.
- **Setting:** `set wifi_deep_sleep maybe` is refused, `off` and `on` are accepted, and the value survives a reset. With it on, an overnight doze of 27,034 s stayed in `max modem` (75% light sleep, about 12 wake-ups a second); the low-battery alert lit the screen and gave `min modem`, the next doze `max modem`, and USB `off`. With it on and with it off, USB gave `off` at start-up. With it off, the two discharges below ran without a serial log (the board restarted when plugged back in, which clears the log), so that `off` never reaches `max modem` on the watch was not seen in a log; the setting read `off` before and after them, and host tests cover the rule.
- **Connection:** online through every doze and discharge, with a battery reading every 30 s and no gap longer than 2 min until the cell ran out. A text turn worked on USB with the setting off. Voice and text turns during the first discharge worked as before; no turn was made on battery on the second image.
- **Battery life:** each run starts from a full charge, unplugged with `battery_log` reading every 30 s, under light use with the screen mostly dark. The end is the last reading before the cell ran out.

  | Image | `wifi_deep_sleep` | Unplugged | To 15% | To the end |
  |---|---|---|---|---|
  | older `dev-206-next` at `ee57539` (before the change) | (minimum only) | 4,126 mV | 5 h 59 min | 8 h 14 min (3,038 mV) |
  | `a483c88` + first commit | (on) | 4,173 mV | 6 h 52 min | 9 h 19 min (3,047 mV) |
  | `5fbbc77` + both commits | on | 4,130 mV | 6 h 32 min | not run down: plugged in at 15% |
  | `5fbbc77` + both commits | off | 4,126 mV | 6 h 22 min | 9 h 00 min (2,992 mV) |
  | `5fbbc77` + both commits | off | 4,131 mV | 6 h 29 min | 8 h 52 min (3,039 mV) |

  On the same image, the run with the setting on reached 15% 3 to 10 min later than the two runs with it off, which is within the spread between the two runs with it off. These runs show no clear battery gain from maximum modem sleep on this board. The 1 h 05 min between the first two rows came mostly from other changes between those images. Use was not controlled between runs.
- **Not measured:** the current draw in each mode.

## Waveshare AMOLED-2.16 physical smoke check

- **Board / revision:** Waveshare ESP32-S3-Touch-AMOLED-2.16, SKU 33969. USB discovery reported ESP32-S3 chip revision v0.2, 16 MB flash and 8 MB octal PSRAM (gen-3 die, 80 MHz). PCB revision not established.
- **Firmware:** local version 0.2.0 on branch `feat/waveshare-esp32s3-touch-amoled-216`, built with ESP-IDF 6.1.0 via PlatformIO using `esp32s3-touch-amoled-216`. Not a published release.
- **Host:** macOS. USB install through the board's own USB Serial/JTAG port; live Hermes gateway not connected for this smoke check (device entered its unpaired softAP setup mode as intended).
- **Boot / display:** 2nd-stage bootloader and app load; `CO5300 480x480 ready`; PSRAM found and memory test OK; internal heap 211 KB free plus 7673 KB PSRAM. The boot log is summarized here; the full log was not attached to the PR.
- **Codecs:** `codecs: speaker ready, microphones ready (es7210)`; ES8311 (speaker) and ES7210 (dual MIC1/MIC2) both open; ES7210 unmuted with both inputs enabled.
- **Touch:** `touch ready, key off, encoder off`; CST9220 touch task started on its I2C 0x5A bus.
- **Power:** `AXP2101 reporting ready`; charging and supply settings unchanged. USB power only; no battery was connected.
- **Identity:** device ready with board tag `esp32s3-touch-amoled-2.16`, fw 0.2.0.
- **Not verified in this smoke check:** Wi-Fi connection to a real gateway, pairing and persistence, microphone capture level, speaker playback, touch coordinate accuracy and orientation, the PWR key, battery operation, volume/brightness steps, OTA, and a long session. The touch orientation was changed during review to match Waveshare's BSP and has not been checked on the board. The port stays experimental until the full [checklist](#record-a-physical-test) is completed.

## Waveshare AMOLED-2.16 partial physical report

Second unit and a later firmware than the smoke check above. What changes with it: pairing, a real Wi-Fi join, a complete voice turn and device actions are now confirmed on this board; touch coordinates, the PWR key, OTA, persistence and battery still are not.

- **Board / revision:** Waveshare ESP32-S3-Touch-AMOLED-2.16, SKU 33969, no battery fitted. `esptool flash-id` reported an ESP32-S3 (QFN56), chip revision v0.2, dual core plus LP core at 240 MHz, 16 MB flash (quad, 3.3 V) and 8 MB embedded PSRAM. PCB revision not marked on the unit.
- **Firmware:** published release 0.5.0, image `hermes-gadget-esp32s3-touch-amoled-216-0.5.0.bin`. Its SHA-256 was compared with `SHA256SUMS` from the same release before writing. Flashed with esptool 5.4.0 at address `0x0` over the board's own USB Serial/JTAG port; `Hash of data verified`.
- **Hermes version / host OS:** Hermes Agent v0.23.0 on Ubuntu, Gadget plugin installed from the v0.5.0 commit. The flashing host is a separate Linux machine; the board is not attached to the Hermes host by USB and reaches it over Wi-Fi only.
- **USB install and recovery:** writing the full image works over USB. The board does not start the application after the write — it stays in the ROM download mode, with no USB log output and no DHCP attempt, until the cable is unplugged and plugged in again. Power-cycling is part of the install, not an optional step.
- **Boot / display:** `CO5300 480x480` panel comes up; the Ready face and the pairing screen render upright and readable. `diag` reports 180 KB internal heap free and 5 026 492 of 8 388 608 bytes PSRAM free on a running, paired device.
- **Codecs and bus:** `diag` lists `display co5300`, `microphone es7210`, `speaker es8311`, `touch true`, `rtc pcf85063`, `imu none`; I²C answered at `0x18`, `0x34`, `0x40`, `0x51`, `0x5a` and `0x6b`.
- **Pairing:** the panel showed a pairing code, `hermes pairing approve gadget <code>` accepted it, and the device reported `ONLINE` and registered with board tag `esp32s3-touch-amoled-2.16` and fw 0.5.0. Persistence across a power cycle was not checked.
- **Microphone / speaker / interruption:** one hold-to-talk turn in German completed end to end — the transcript arrived at the host with `echo_transcripts`, the answer appeared on the panel and was spoken through the speaker. At the default level the reply was too quiet for desk use; raising it through the device's own `speaker.volume` action (`{"percent": 100}`) fixed that. The actions this device advertises are `speaker.volume`, `screen.brightness`, `screen.language`, `timer.start`, `timer.cancel` and `timer.status`. The `playback ended:` line with the reply's underruns was not recorded. Cancelling a recording and interrupting a playing reply were not tested.
- **Network:** joined the real 2.4 GHz network (WPA3-SAE, PMF capable) instead of the setup softAP. The first association landed on a mesh node at −78 to −80 dBm and never obtained an address: the station reported `joined true`, but `IP_EVENT_STA_GOT_IP` never fired, so the app stayed in `phase no_network` with `connection.network` reading `Wi-Fi lost (reason 8 assoc leave, rssi -78)` and `attempts 0`. The same unit and MAC obtained a lease immediately at the same host once it was moved next to a node with better coverage (−60 dBm on an earlier ESPHome build of this board). The cause of the failed lease is not known: the two attempts used different mesh nodes, the −60 dBm figure comes from other firmware, and the firmware, gateway, DHCP server, phone setup and USB setup were not varied.
- **Power and battery:** no battery fitted. `diag` reports `battery_present false`, `external_power true` and `charge_current_ma 200`; other AXP2101 readings were not exercised.
- **Failed or untested steps:** touch coordinates and orientation during normal use, the PWR key, brightness steps, identity and pairing persistence across a power cycle, network-loss recovery, cancel and interrupt, phone setup with a wrong password and its expiry, USB setup after phone setup closes, OTA into the other slot, rollback, battery operation and the two-hour session. The port stays **experimental** until the full [checklist](#record-a-physical-test) is completed.
- **Sanitized diagnostics:** the `diag` lines quoted above are the parts, I²C, memory and power fields only. No network name, address, token or key is included.

## M5Stack StopWatch partial physical report

One unit, owner-operated, on a home LAN, over one day. Most of what follows was measured on earlier builds of this port, which drove the two helper chips with the predecessor's code (the StopWatch port in allinnb/hermes-gadget-sdk) on the same `main` (`e053748`); this board's commit, with the rewritten driver, then ran for about half an hour, alone and with four pending core changes merged (a 60 s recording limit, the voice detector's low-pass, dropped silent recordings and the USB Serial/JTAG interrupt mask). Each item says which it was where that matters. A later build added the battery percentage, the motion sensor and the clock; the items **Battery percentage** and **Motion and clock** are from that build.

- **Board / revision:** M5Stack StopWatch, SKU C152. `esptool flash-id` reported an ESP32-S3 (chip revision v0.2), 16 MB flash and 8 MB octal PSRAM. Whether the unit is hardware v1.0 or v1.0.1 was not established.
- **Firmware:** local builds with ESP-IDF 6.1.0 through PlatformIO 6.2.0 (platform espressif32 8.0.0), environment `m5stack-stopwatch`; not a published release. Application images of 1 683 296 and 1 688 064 bytes, and 1 689 440 for the later build; 17% of the OTA slot free.
- **Hermes version / host OS:** Hermes Agent 0.23.x on Linux in a container, Gadget plugin installed from tag `v0.5.0`. The flashing host is a separate Linux laptop.
- **USB install and recovery:** the factory flash was read in full before the first write (16 MiB, SHA-256 recorded locally). The first installation of this port's predecessor went over USB after a full erase; every build named here was installed over the air. Restoring the factory image was not attempted.
- **Pairing and persistence:** the device identity, the access token, the pairing and the Wi-Fi settings survived seventeen over-the-air updates and several restarts, including one through the power manager's shutdown. An unapproved device was not tried.
- **Display / buttons / touch:** `diag` lists `display co5300`, `touch true` and I2C devices `0x15`, `0x18`, `0x32`, `0x4f`, `0x68`, `0x6e`. On this board's commit the owner reports the device working with nothing unusual. On the later build the red key's short press turned the screen off and on, blue and yellow together opened settings, a tap registered after a minute without touching, and a reply played without clicks. Orientation, colors and tap coordinates were not checked one by one.
- **Microphone / speaker / interruption:** voice turns through the gateway with correct transcripts, recordings of up to 45 s, each complete at the hub with no sequence gaps (earlier builds, with the 60 s change; 30 s is this commit's limit). On this board's commit three replies played with `0 underruns`, with the amplifier switched by the driver. Speech measures 300–800 RMS per 13 ms block below 3.4 kHz at 24 dB, room noise 25–100. With the predecessor's default floor of 500, tap mode ended recordings after 3.5–4.4 s mid-sentence; tap mode with the floor of 180 was replayed against those recordings on the host and not yet used on the device. Cancelling with the yellow key during a recording works. Interrupting a playing reply was not checked.
- **A tone on USB power:** on USB with a nearly full cell, every recording carries a 10.4 kHz tone in bursts of 0.1–1 s, about 30% of the time, at 170–310 RMS. Six of six recordings on battery have none, the first two seconds after unplugging; five of five on a wall charger have it; and after eight minutes on battery, the first recording back on USB had none while the cell charged without pause, with the tone returning as the charger began to cycle. It is present with the charger disabled (M5PM1 `PWR_CFG` bit 0), with the recording buffer off and with the Listening screen still, and on the predecessor's firmware as well. Six clean recordings with the tone mixed in at one and at four times its level transcribed like the clean ones (four word for word, two within Whisper's usual variation). Which part of the supply path makes it is not known.
- **Network loss and recovery:** the gateway was restarted at least eight times and the device was back online within seconds each time. Wi-Fi loss, phone setup and its expiry were not exercised on this build.
- **Power and battery:** `status` reports `battery_mv`, `external_power` and `charging`. On USB the charger's status pin goes with the cell about 40 mV higher and VIN about 60 mV lower, which confirms its polarity; near a full cell it changes every 5–65 s. Unplugging and plugging in show within seconds. Two over-the-air updates ran on battery, one at 3872 mV. **Power off** from the device shut it down and it restarted on USB power. Dimming, the screen timeout and the Wi-Fi power saving on battery were not measured.
- **Battery percentage:** one discharge from full to the power manager's shutdown took 6 h 25 min with the screen on (4138 mV to 3000 mV, a reading every 30 s), and one charge on a laptop's USB port from that state took 2 h 37 min until the charger rested; the two curves in `drivers/battery_curve.hpp` are fitted to those runs and reproduce them within 3 points (discharge) and 2 points (charge). They were not checked against a second run, and the charge current was not measured. On the device: 100 on USB with the charger resting and while it topped the cell up (4116–4180 mV), 100 at 4162 mV and 97 at 4106 mV on battery, and 99 at 4156 mV charging after that.
- **Motion and clock:** the boot log has `bmi270 ready` and `diag` lists `imu bmi270` and `rtc rx8130`. With the profile's axis mapping `diag` read `motion` −10/−35/1015 lying screen up, 991/−22/30 standing on the left edge and 93/−998/12 standing on the top edge. Face-down sleep darkened the screen and woke it again. The first start with the clock logged `time is invalid` and then `RTC set from network time`; the next restart, an over-the-air update, logged `clock seeded from the RTC` with a time that matched the host's to the second. Keeping time while switched off was not tried.
- **OTA / rollback:** seventeen over-the-air installs of 1.5–1.7 MB took 18–28 s each, and each new image reached Hermes within about seven seconds of starting and was kept; the last two were this board's commit and the merged build. The later build went on in two further installs of 25 and 26 s, kept the same way. A rollback was not provoked.
- **A boot loop on the predecessor, and its cause:** plugged into USB while running on battery, after esptool had talked to it earlier in the same power cycle, the device restarted every 3.8 s from the interrupt watchdog inside `usb_serial_jtag_driver_install`. The USB Serial/JTAG block then had `BUS_RESET` enabled besides the driver's own interrupts (`int_ena 0x0204`; `0x0004` after a power cycle). It was not provoked again. The interrupt-mask change is the remedy and is not part of this build.
- **Two-hour session:** not run as such. The device was in use for about six hours across the builds, more than a hundred recordings reached the hub, and after the boot loop below no reset happened that was not an update, a deliberate power-off or a reset from the USB host.
- **Failed or untested steps:** the exact PCB revision; a full check of orientation, colors and tap coordinates; interrupting a reply; volume and brightness steps; the hardware checks in settings; Wi-Fi loss and phone setup; an unapproved device; a second discharge and charge to check the curves against, dimming and Wi-Fi power saving on battery; the clock across a power-off; a provoked rollback; a planned two-hour session; restoring the factory image. The touch interrupt and the vibration motor are not used by this port.
- **Sanitized logs and diagnostics:** the figures above come from the device's console, the hub's log and the recordings the hub received. No network name, address, token, key or transcript beyond the test phrases is included.

The port stays experimental. This report covers what one day of bring-up established, not the complete physical checklist.

## Cardputer ADV port status

The `cardputer-adv` profile targets M5Stack K132-Adv with Stamp-S3A
(ESP32-S3FN8, 8 MB flash, no PSRAM). It stays **experimental** until the full
physical checklist below is completed. A successful build or a host test does
not verify display orientation, key wiring or analog audio quality.

Implemented: ST7789 240x135 display and backlight; ES8311 microphone and speaker;
TCA8418 keyboard; G0 push-to-talk; USB provisioning; calibrated battery voltage.
The text editor sends through the unchanged Hermes Gadget protocol.

Not implemented: SD storage, IR, BMI270 motion, battery percentage, charge-state
telemetry or software shutdown. The mechanical power switch remains usable.
Without PSRAM, voice streams live and is not retained through a lost connection.
Keyboard entry is ASCII; the normal Gadget font can display Russian replies.

The owner reports working keyboard/text entry, G0 voice requests/responses and
Wi-Fi settings retained through an off/on cycle on the installed 0.5.0-based
port. The owner also confirmed display readability/orientation/colors, text and
voice requests on battery with USB disconnected, and successful requests after
Fn+Z screen off/on. Battery endurance is untested. Network-loss recovery was
skipped at the owner's request. A later test on the rebased port plus a
Cardputer-only OTA receive-buffer fix verified app-only USB installation,
OTA into the other slot and automatic rollback after a deliberately offline
candidate's five-minute probation. Wi-Fi, identity and pairing survived; see
[OTA and rollback report](hardware.md#ota-and-rollback-report). Full physical
verification is still pending. The [review-build recheck](hardware.md#cardputer-adv-review-build-recheck)
records a clean build with the shared platform, live boot/OTA confirmation,
and owner-confirmed display, physical keyboard/text send and voice capture
with a spoken reply on that exact build. A subsequent
[receive-ownership follow-up](hardware.md#cardputer-adv-receive-ownership-follow-up)
has software verification only; the device currently runs M5Launcher for
separate experiments.
Results and limitations are recorded in the
[Cardputer ADV section](hardware.md#m5stack-cardputer-adv).

## LCDWIKI ES3C28P physical report

- **Board:** LCDWIKI ES3C28P (spec sheet CR2025-MI6872 V1.0); the PCB revision was not checked. ESP32-S3 (QFN56) revision v0.2; 16 MB flash; 8 MB octal PSRAM. A 3.7 V LiPo cell and a speaker on the board's two 1.25 mm jacks. Powered over USB from a Mac, and from the cell alone for the battery check.
- **Firmware:** builds of [`mathbatistela/hermes-gadget-sdk`](https://github.com/mathbatistela/hermes-gadget-sdk) `main`, a fork based on this repository's `main` (`36c9165`) with this board profile and other local changes on top: an LVGL panel overlay, a screen rotation setting and a yes/no prompt for the plugin. Built with ESP-IDF 6.1.0 through PlatformIO and tested from 2026-11-07 to 2026-11-09. The board profile code is the same as in this branch. Because of the panel overlay those builds use `partitions-16mb.csv` (two 4 MB app slots); this branch's profile builds on its own with the default table, at 1642 KB in the 1984 KB `ota_0` slot.
- **Hermes:** Hermes Agent v0.22.7 on Debian 12, over a plain WebSocket on the local network.
- **USB install and recovery:** installed with `pio run -e lcdwiki-es3c28p -t upload` on the board's USB Serial/JTAG port; esptool verified every write. Wi-Fi, server and pairing survived each install.
- **Pairing and persistence:** paired through the gateway. After a hardware reset over USB the device kept the same device ID and its pairing, and went back online by itself. A manual `reconnect` came back online and paired in under 0.2 s.
- **Display, buttons and touch:** `ili9341 240x320 ready` at boot; the picture is upright in portrait with correct colors. Touch lands on the picture up to the edges and corners. Holding the screen or BOOT records; a swipe down cancels a recording and interrupts a playing reply.
- **Microphone, speaker and interruption:** spoken questions at 30 to 50 cm were transcribed and answered with complete spoken replies; `playback ended: 0 underruns, 0 ms in total`; 0 recording frames lost. `set volume` and `set brightness` apply. The microphone gain is 42 dB: at the default 24 dB, speech peaked near −40 dBFS over a −78 dBFS floor.
- **Diagnostics:** `hermes-gadget diag` lists `display ili9341`, `microphone es8311`, `speaker es8311`, `touch true`, `imu none`, `rtc none`; I²C answered at `0x18` (ES8311) and `0x38` (FT6336G). 104 KB internal heap and 5.5 MB PSRAM free on a running, paired device, with no connection closes over an hour of uptime.
- **Network loss and recovery:** phone Wi-Fi setup joined the network. After a Wi-Fi loss the device reconnected to the network and to Hermes without a reset.
- **Power and battery:** the board runs from the LiPo cell alone. On USB with the cell connected, GPIO 9 read 3962 mV (not metered). There is no charge pin and no software power-off, so neither is reported.
- **OTA and rollback:**
  - `hermes gadget update <device> firmware.bin` from the Hermes host sent a 1.9 MB image in 42 s to `ota_1`. The device restarted into it, logged `hg.ota: kept the new firmware` once it reached Hermes (online and paired within 4 s of boot), reported the new version to `hermes gadget devices`, and kept its settings and pairing.
  - A second image, built with its WebSocket pointed at an unreachable address (a local test edit, reverted), booted from `ota_0` and never reached Hermes. At 300.9 s it logged `the new firmware didn't reach Hermes within 5 minutes; going back to the previous one`, rebooted into the previous firmware from `ota_1`, and was online and paired 3.8 s later with its settings.
  - Both runs used the fork's 4 MB app slots, larger than the 1984 KB slots of this profile's release images.
- **Two-hour session:** repeated voice turns over two hours, with no resets or audio failures.
- **Not verified:** the battery percentage (`set battery_estimate liion`, the rough Li-ion voltage estimate; no measured curve), an unapproved device's actions, phone setup with a wrong password, its cancellation and its ten-minute expiry, and each step on this branch's own default-table build rather than the fork's.
- **Sanitized diagnostics:** the fields quoted above only. No network name, address, token or key is included.

The port stays experimental.

## Seeed SenseCAP Watcher partial physical report

One unit, owner-operated, on a home LAN. Covers bring-up and about 90 minutes online with a real Hermes gateway; most of the checklist is still open.

- **Model / PCB revision:** Seeed Studio SenseCAP Watcher W1-A, hardware revision v0.2. ESP32-S3 (rev v0.2), 32 MB flash, 8 MB octal PSRAM.
- **Firmware version / commit:** local build of 0.5.0 from commit `ac04bac` on the contributor's fork, whose firmware sources match this port's first commit `4b71440`, with ESP-IDF 6.1.0, environment `sensecap-watcher`; not a published release. Installed over USB through the data USB-C port (UART0 via the USB-to-UART bridge), keeping the `nvsfactory` partition.
- **Hermes version / host OS:** Hermes Agent 0.23.1; host OS not recorded. The gateway is reached over Wi-Fi through a `wss://` endpoint, not over USB.
- **Power supply / battery / peripherals:** the built-in battery and USB. Camera/HX6538 and microSD unused and unpowered.
- **USB install and recovery:** the first build booted with every part detected; `diag` lists `display spd2010`, `microphone es7243e`, `speaker es8311`, `touch true`, `key true`; I²C answered at `0x14`, `0x18`, `0x21` and `0x51` (the PCF8563 at `0x51` is not used: `rtc none`). Restoring the factory image was not attempted.
- **Changes since the tested build:** after review, the unused microSD, Himax and Grove supplies are switched off at start-up (`expander_levels.low`), and the power-on press is ignored even when the first key read fails. A build of commit `19a78ec` with both was flashed on the same unit: the screen, audio and **Power off** still work. The failed-first-read path cannot be provoked on purpose and is not exercised.
- **Pairing and persistence:** paired with the gateway and online (`phase online`, `paired true`). Persistence across a power cycle was not checked.
- **Display / buttons / touch:** on the first build a held touch ended and restarted every few polls and the wheel did nothing visible. With touch read only while PCA9535 P0.5 (INT) is low, two quadrature steps per detent and the reversed scroll direction, holding the screen to talk and wheel scrolling both work: `diag` reports `read_on expander_int`, 12 194 reads with 0 errors, 1 524 touch events, and 436 encoder edges for 25 detents. Pressing the wheel cancels (CANCEL). Orientation and tap coordinates were not checked one by one.
- **Microphone / speaker / interruption:** complete voice turns through the gateway: a 9 699 ms recording with 0 frames lost and a link backlog peak of 26 ms, and the reply played through the speaker. On one reply the log had `playback buffer full, dropped 77314 B cumulative` and `playback ended: 6 underruns, 3769 ms in total, longest 2777 ms; 665726 B played, 77314 B dropped, in 17501 ms (0.79x real time)`, so part of that reply was lost. Cancelling with the wheel press works; interrupting a playing reply was not checked separately. Starting a recording logs `i2s_channel_disable(1516): the channel has not been enabled yet` with no effect seen.
- **Network loss and recovery:** over the session the link closed several times at −32 to −37 dBm, mostly `no PONG received for more than 120 seconds`, once with a 1 924 B send in flight for 10 s during a recording; the device reconnected each time, and the held recording was resent with none dropped. The cause (device, network or the gateway's endpoint) is not known. Deliberate Wi-Fi loss and phone setup were not exercised.
- **Power and battery:** `battery_mv` reads 4032 on USB and 3812 later on; the board stays on once started, which needs the PCA9535 supply latch, and **Power off** turns it off, after which the wheel starts it again. The `diag` above was taken after a reset with `reset_reason brownout` at that charge level; what drew the supply down is not known. Charge state is not reported.
- **OTA / rollback:** not tested.
- **Two-hour session:** not run as such; about 89 minutes of uptime with 60 KB of internal heap free (36 KB minimum) and 4 MB of PSRAM free.
- **Failed or untested steps:** pairing persistence across a power cycle, interrupting a playing reply, volume and brightness steps, battery charge state, Wi-Fi loss and phone setup, OTA and rollback, a two-hour session, and the cause of the brownout and the dropped playback audio. The port stays **experimental** until the full [checklist](#record-a-physical-test) is completed.
- **Sanitized logs and diagnostics:** the figures above come from `hermes-gadget diag`. No network name, address, server name, token or key is included.

## Espressif ESP32-S3-BOX-3 partial physical report

One unit, owner-operated on a home network, reported by craftyshaun in [#335](https://github.com/Adolanium/hermes-gadget-sdk/issues/335). It covers the ILI9342/GT911 panel revision only.

- **Model / PCB revision:** Espressif ESP32-S3-BOX-3, confirmed from the retail box, which also held the dock and the breadboard. The firmware detected the GT911 touch controller and so drove the ILI9342. `diag` reports 16 MB PSRAM. PCB revision not reported.
- **Firmware version / commit:** `esp32-s3-box-3` profile reporting 0.5.0, built on 2026-11-17 with ESP-IDF 6.1.0 (ELF SHA-256 prefix `faba17750b62b2ad`). It was built after the 0.5.0 release of 2026-11-05, so it is not the published release image; the commit was not reported.
- **Boot / drivers:** the log reports `ili9342 320x240 ready`, the ES8311 and the ES7210 (MIC1 and MIC2) in slave mode, `codecs: speaker ready, microphones ready (es7210)` and the GT911 (`TouchPad_ID:0x39,0x31,0x31`, config version 65), then `touch ready`. `diag` lists display ili9342, microphone es7210, speaker es8311, touch yes, no IMU and no RTC; I2C answered at `0x18`, `0x40`, `0x5d` and `0x68`. The profile reads no device at `0x68`.
- **Running device:** after 55 minutes online and paired, `diag` showed crash state `none`, no dropped events, 166 551 touch reads with no read errors, 119 KB internal heap free (56 KB lowest) and 12.6 MB of 16 MB PSRAM free.
- **Network:** the first Wi-Fi attempt after power-on failed with reason 202 (auth failed); the retry 90 ms later joined at −49 dBm, and the device reached the gateway about 4.5 s after boot.
- **Owner checks:** pairing stays after a reboot, complete voice turns work, and so do multiple profiles and profile pictures.
- **Failed or untested steps:** display orientation and colours, touch coordinates in each corner, BOOT to talk, swipe-down cancel, interrupting a reply, the hardware mute button, brightness and screen timeout, network-loss recovery, phone setup, OTA and rollback, a two-hour session, a 0.6.0 build, and the ST7789/TT21100 revision. The port stays **experimental** until the full [checklist](#record-a-physical-test) is completed.
- **Sanitized logs and diagnostics:** the figures above come from the owner's `hermes-gadget diag` report. No network name, address, server name, token or key is included.

## Espressif ESP-Mosaico first physical report

One unit, owner-operated, reported by AbeerVaishnav13 on 2026-12-01 in [#333](https://github.com/Adolanium/hermes-gadget-sdk/issues/333) with two photographs. It is the first run of the `esp-mosaico` profile on a board. The report is a short statement that everything works; no log or `diag` report came with it, so most of the checklist is still open.

- **Model / PCB revision:** Espressif ESP-Mosaico. The CoreBoard revision was not reported. The profile supports V1.2 only (a V1.0 board swaps the display's reset and clock pins), so a working screen points to V1.2, but the owner has not confirmed it.
- **Firmware version / commit:** the `esp-mosaico` profile, built from source after the instructions in #333 (a clone of `main`, ESP-IDF 6.1.1 or later); the commit and the ESP-IDF version were not reported.
- **Hermes version / host OS:** not reported.
- **Power supply / battery / peripherals:** not reported. In one photograph a camera expansion module sits on the left connector; the firmware does not use it.
- **USB install and recovery:** the source build was flashed and ran. The steps used and the boot log were not reported.
- **Pairing and persistence:** one photograph shows the home screen with the top bar reading online. Pairing across a restart was not reported.
- **Display / buttons / touch:** the owner reports that touch and the button work. In the photographs the Wi-Fi setup screen (QR code, network name and address) and the home screen (mascot, "Hi, I'm Hermes", "Hold the screen to talk") are upright and not mirrored, with white text on the bars. The panel's rounded corners cut the first and last letters of the top bar ("ermes Gadget", "ONLIN"). Which button was pressed (the Function key is the only one the firmware reads), the swipe-down cancel and tap coordinates were not reported.
- **Microphone / speaker / interruption:** the owner reports that the microphone and the speaker work as expected. The microphone level at 36 dB gain, the `playback ended:` line and interrupting a reply were not reported.
- **Network loss and recovery:** one photograph shows the phone setup screen and the other shows the device online. Wi-Fi loss, wrong passwords and the ten-minute expiry were not reported.
- **Power and battery:** not implemented in this port (no BQ27220 driver); nothing reported.
- **OTA / rollback:** not reported.
- **Two-hour session:** not reported.
- **Failed or untested steps:** the owner reported nothing as failing. Seen in the photographs and open: the panel's rounded corners cut the first and last letters of the top bar. Not reported: the CoreBoard revision, the commit flashed, the boot log (the `CO5300 480x480 ready`, codec and `touch ready` lines, and the absence of `soft start of the GPIO 60 rail failed`), the I2C scan, which button was pressed, the microphone level, pairing persistence, network recovery, OTA and a two-hour session. The battery gauge, the IMU and a USB console are not implemented. The port stays **experimental** until the full [checklist](#record-a-physical-test) is completed.
- **Sanitized logs and diagnostics:** none attached. The statements above come from the owner's comment and the two photographs. One photograph shows the temporary setup network's name and password, which are not repeated here.

## FoloToy AI Passport partial physical report

One unit, owner-operated on a home LAN, over three days of local builds of this port. Figures are from the build named below unless a line says otherwise.

- **Board / revision:** FoloToy AI Passport, an ESP32-C3 with 8 MB flash, no PSRAM and a 500 mAh cell. PCB revision not marked on the unit. `diag` reports board `ai-passport`; the chip type and 8 MB of flash come from the profile and FoloToy's documentation, as the output of `esptool flash-id` on this unit was not kept.
- **Firmware:** a local build of the port, `0.6.0`, ESP-IDF v6.1.1, compiled 2026-11-30 10:51:02; the device reports ELF SHA-256 prefix `79c6490eed230e9f`. The application image is 1 745 680 bytes, 14 % of the 2 031 616-byte OTA slot free.
- **Hermes version / host OS:** Hermes Agent v0.23.5 on macOS 27.3. The gateway is reached over Wi-Fi at `ws://192.168.31.226:8765/gadget`, not over USB.
- **USB install and recovery:** the merged image was written at `0x0` over the chip's USB Serial/JTAG port. Reading back from `0x20000` for 1 745 680 bytes matched the merged file byte for byte. The write replaced the device's whole NVS: its device id, Wi-Fi credentials and pairing were gone and the unit enrolled as a new device, so on this chip a merged image at `0x0` is **not** a way to keep the identity — flash the app partition with `idf.py flash` instead. Restoring FoloToy's factory firmware was not attempted.
- **Boot / drivers:** no `the reserved 60-row band does not fit` error. `diag` lists `display st7789`, `microphone es8311`, `speaker es8311`, `touch false`, `imu none` and `rtc none`, with I²C answering at `0x18` (the ES8311) and `0x63` (the CW2017). `parts.key` reads **false** although all three keys work: the ADC ladder is not a `key` part, so the parts table has no line for it.
- **Running device:** 365 s of uptime, reset reason `power-on`; 42 924 B of internal heap free with 2 884 B as the lowest seen and a 16 384 B largest block, 34 768 B of DMA heap free, no dropped events. With a single core the IDLE task carries 89 % of the CPU and `main` 8 %.
- **Display / keys:** the Ready face and the pairing prompt render upright in portrait and are readable; colours were not compared against a reference. Up and Down move the selection. One tap on ok starts a recording and a second tap sends it (the profile starts in tap mode); holding ok for 800 ms cancels, and the CANCEL tap is sent while the key is still held, which is the fix for the earlier order that sent the recording when the key was released first. Not run on the unit: the last change to the hold, made after this report. A press withheld over an open tap-mode recording or a question now ends, at the hold threshold, in the same CANCEL tap, so the recording is discarded and the question answered "no"; in the build tested here that hold only dropped the press. Host tests cover the calls (`firmware/tests/test_app.cpp`, "one key for TALK and CANCEL").
- **Microphone / speaker / interruption:** complete voice turns through the gateway. `diag` reports the last recording as 2 766 ms with 0 frames lost. Two turns took 18.9 s and 60.0 s end to end on the host and returned replies of 19 and 156 characters, which the speaker played. The host had no libopus, so replies reached the device as PCM16 (`libopus not found: gadgets get PCM16 speaker audio`); that is a host condition, not this board's. A `playback ended:` line is not in the hub log, so underruns were not recorded. Interrupting a playing reply was not checked.
- **Network:** joined the 2.4 GHz network `wzy` on channel 6 at −51 dBm with `192.168.31.72`, and `diag` reports `closes_total 0` for the reported window. Wi-Fi setup ran from the device's own softAP (`Hermes-3E79`, portal at `192.168.4.1`), with the QR code drawn on the panel by the firmware, and the device then joined `wzy`. After a gateway restart and a dropped link the device reconnected on its own.
- **Power and battery:** the CW2017 reported 4 033 mV and 94 % at the time of the report, and 3 900–4 100 mV with 92–98 % over the session. The charge LED on the case is not readable by the firmware, so no charge state is reported; there is no software power-off. Screen timeout, wake by key and a discharge curve were not measured.
- **OTA / rollback:** not tested. `diag` reports `ota_0` running, `ota_1` next, probation false.
- **Saved crash:** `diag` returns one saved record from this build: task `main`, `pc 0x4038a124` which symbolises to `panic_abort` (`esp_system/panic.c:509`), `ra 0x4038a0e8` (`esp_vApplicationTickHook`), `mcause 0x2` (illegal instruction). It was seen while the port was being brought up and did not recur in the 365 s of this run; what triggered it is not established.
- **Failed or untested steps:** the hold over a withheld press as it is now (see Display / keys), charge state, software power-off, screen timeout and wake, a battery discharge curve, phone setup with a wrong password and its ten-minute expiry, USB setup after phone setup closes, recovery from a Wi-Fi loss that the device must find by itself, OTA and rollback, a two-hour session, the device actions this profile advertises, and the cause of the saved panic. The port stays **experimental** until the full [checklist](#record-a-physical-test) is completed.
- **Sanitized logs and diagnostics:** the figures above come from `hermes gadget diag` and the gateway's log. No network name, address, token or key beyond the LAN detail already needed to describe the link is included.

## Waveshare 1.46 Bluetooth enable check

Tested with build `a758a87aa040bdc8` (2,144,096-byte app), which includes the prerequisite BLE data-length and `get name` fixes. It uses `partitions-16mb.csv`: app slots `ota_0` at 0x20000 and `ota_1` at 0x420000, each 4 MB, 49% free. The partition table and app were flashed over USB at 0x8000 and 0x20000 without changing the NVS or OTA-data offsets; the existing gateway pairing and Wi-Fi settings survived. Boot logs `hg.phone: Bluetooth ready`; `status` reports the `phone` and `relay` objects. `diag` shortly after reboot reported 38,095 bytes internal free (minimum 10,684, largest free block 25,600) and 5,210,636 bytes PSRAM free. `phone pair` logged `pairing open` and advertising; a host Bluetooth scan listed `Hermes Gadget` at `C4:9E:7E:0E:4F:BA`; `phone pair close` logged `pairing closed` and stopped advertising.

On one 1.46 unit (exact revision unknown), an Android phone running nRF Connect paired and later reconnected with the stored bond during the build checks. After connection the phone reported AES encryption enabled, LE 2M in both directions, Service Changed then the expected service and characteristic list, and complete Reply notifications ending in `00`. `status` returned board `esp32-s3-touch-lcd-146`, firmware 0.7.0, phase online, paired true and relay link `auto`, active false. `get name` returned `Hermes Gadget` after its fix, `get volume` returned `40`, and reading the relay characteristic returned `81-00-00` (PSM 0x0081 little-endian, request flag clear).

Two defects surfaced during these checks and were fixed separately: a duplicate HCI Set Data Length request after connect timed out with `HCI wait for ack returned 19`, dropped the connection after about 20 seconds and left GATT services missing; and `get name` returned an empty stored override instead of the effective default name. After both fixes, reconnect, discovery and the command sequence completed without BLE errors. Wrong-passkey rejection, pairing timeout, a second phone, recording and voice-turn coexistence, relay traffic, OTA/rollback and the rest of the [Bluetooth checklist](#bluetooth) remain untested. Bluetooth stays experimental on this revision.

## Record a physical test

Run this checklist for each board revision and release candidate. Report failed and untested steps explicitly. Do not publish Wi-Fi passwords, access tokens, device keys, or private conversation content.

1. Record the model, PCB revision, flash and PSRAM, firmware commit/version, host OS, Hermes version, power supply, and connected peripherals. Include photographs of the board label and wiring when useful.
2. Install through USB. Check the detected chip and memory, boot logs, display orientation, colors, and readable pairing code.
3. Pair with Hermes. Restart the device and confirm that its identity and pairing survive. Confirm that an unapproved device cannot issue actions.
4. Hold TALK, speak, and release. Check the microphone level, transcript, and a complete spoken reply. The serial log's `playback ended:` line after the reply gives the number and length of underruns, the times the speaker ran out of audio; include it in the report. Cancel a recording and interrupt a playing reply. Verify every physical button and touch gesture.
5. Test volume and brightness where available. Run the device's hardware checks when its firmware provides them. Record speaker distortion, missing audio, display corruption, or unexpected resets.
6. Disconnect and restore Wi-Fi and the gateway. Confirm recovery without resetting the device identity. Test phone setup with valid and wrong passwords, cancellation, its ten-minute expiry, and recovery to the previous network. Confirm the temporary page is unreachable from the station address. Check USB setup after phone setup closes.
7. On battery-capable ports, record charging, voltage/percentage, dimming, sleep, wake, and power-button results. Mark unsupported power functions as not implemented. Check USB and battery operation separately.
8. Install an OTA update for this exact board. Confirm that settings survive and the new version reaches Hermes. On a recoverable test unit, verify rollback with a candidate that cannot reach the gateway. Keep a USB recovery path ready.
9. Run a two-hour session with repeated voice turns and reconnects. Record resets, audio failures, and memory trends rather than only the final state.
10. Attach a sanitized `hermes-gadget diag --port PORT` report and the relevant logs to the pull request or issue.

Use this report format:

```text
Model / PCB revision:
Firmware version / commit:
Hermes version / host OS:
Flash / PSRAM:
Power supply / battery / peripherals:
USB install and recovery:
Pairing and persistence:
Display / buttons / touch:
Microphone / speaker / interruption:
Network loss and recovery:
Power and battery:
OTA / rollback:
Two-hour session:
Failed or untested steps:
Sanitized logs and diagnostics:
```

## Bluetooth

The [phone app link](protocol.md#phone-app-over-bluetooth) is experimental on the AMOLED-2.06 and still needs the full checklist before release. It is enabled on the Waveshare 1.46 too, where pairing, reconnection and GATT console commands were checked; voice, relay and the rest of the checklist remain pending. Both boards carry the [relay](protocol.md#relay-over-bluetooth); it is off on every other board. Turning Bluetooth on adds NimBLE, ESP-IDF's Bluetooth LE stack, to the image: about 204 KB of flash on the AMOLED-1.75C (measured: 1,335,152 → 1,543,968 bytes) plus its RAM once it runs. Bluetooth also shares the antenna with Wi-Fi. So each board turns it on only after someone has checked it on that board.

Start with the board configuration below, check flash and RAM headroom, then flash over USB:

1. In `firmware/esp32/main/board.cpp`, set `b.bluetooth = true;` in the board's section.
2. Append these lines to `firmware/esp32/boards/<board>/sdkconfig.defaults`:

   ```text
   # Bluetooth phone link (docs/hardware-validation.md#bluetooth).
   CONFIG_BT_ENABLED=y
   # CONFIG_BT_BLUEDROID_ENABLED is not set
   CONFIG_BT_NIMBLE_ENABLED=y
   # CONFIG_BT_NIMBLE_ROLE_CENTRAL is not set
   # CONFIG_BT_NIMBLE_ROLE_OBSERVER is not set
   CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
   CONFIG_BT_NIMBLE_NVS_PERSIST=y
   ```

   The [relay](protocol.md#relay-over-bluetooth) also needs one L2CAP channel:

   ```text
   CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM=1
   ```

   Without it the phone app link still works, but the relay never starts and the `link` setting acts as `wifi`.

3. Check that the image fits both OTA slots with the required free space. If it does not, choose a partition table that fits the physical flash and enlarge both slots. Changing the table requires a USB upgrade. Back up first.
4. Measure minimum free internal RAM during boot, Wi-Fi connection and voice turns. On the AMOLED-2.06 use the checked-in `partitions-16mb.csv` layout (4 MB app slots), `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y` with internal NimBLE allocation disabled, and `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096`. The previous internal-memory settings caused a boot crash. Use external allocation only on boards with PSRAM.

Delete the generated `firmware/esp32/sdkconfig.<board>` before building, or the configuration check stops the build. A board with the flag but without these lines logs `this board enables Bluetooth, but the build has no NimBLE` and runs without the link.

With no app yet, use a generic Bluetooth LE app such as nRF Connect or LightBlue. Check:

1. **Boot:** the log shows `hg.phone: Bluetooth ready`. Record `diag` free memory with Bluetooth on and off.
2. **Silence:** with no phone paired, the phone's scanner doesn't see the device.
3. **Pairing:** **Phone app** in device settings shows the pairing screen and the device appears in the scanner. Writing to the command characteristic makes the phone ask for a code; the screen shows six digits; typing them pairs. Disconnect immediately after both a successful and a failed attempt and verify the pairing screen closes. A wrong code fails, and so does pairing after the two minutes are up or after CANCEL.
4. **Commands:** subscribe to the reply characteristic, write `status`, `get name`, `set volume 40` and `diag log`. Each reply arrives complete and ends with a `0x00` byte, including the long `diag log`.
   - On a board with the recording buffer enabled, hold TALK on the watch. Check that phone `new-session`, `cancel` and `talk` fail during capture. Keep Bluetooth connected and stop the dedicated test gateway during capture. Wait for the watch to show it is offline before releasing TALK.
   - Keep the gateway offline. Verify **Reconnecting to send...** before each of the three phone commands and check that each fails. Restore the gateway within the 45-second recording deadline. If the message disappears early or the deadline expires, repeat with a fresh recording. Verify Hermes receives the complete recording once with the original request ID.
   - After `audio.end`, send Bluetooth `cancel` while Hermes is responding. Verify the command fails and the turn continues. Confirm the wearer can still cancel on the watch.
   - With an approval on screen, verify Bluetooth `yes`, `no`, `talk` and `cancel` fail even after the buttons arm. Replace one choice with another and verify a delayed `choose 1` cannot answer it. Answer on the watch and check Hermes receives only that reply.
5. **Wi-Fi setup:** Verify phone writes to `wifi_ssid` and `wifi_pass`, network changes and `settings` are refused. Open settings on the watch and check phone button commands cannot activate setup. Confirm local Wi-Fi setup still works.
6. **Reconnect:** after a restart, the paired phone reconnects and sends commands without pairing again.
7. **Refusal:** a second phone that hasn't paired can't write commands, and can't pair while pairing is closed.
8. **Forget:** Queue another command behind `phone forget` and check that it has no effect. Confirm the phone disconnects after the reply and advertising stops. Restart immediately after success and verify the old phone cannot reconnect. Pair again and confirm `status` works over Bluetooth. Verify Bluetooth rejects `factory-reset` and `forget-key` and `status` still works. Run `factory-reset` over USB. A failed bond erase must return an error.
   - Restore Wi-Fi and gateway settings, pair a phone and confirm Bluetooth `status` works. Boot an unconfirmed update. Verify Bluetooth stays off and USB factory reset fails until a direct welcome confirms the image. Confirm the phone reconnects without pairing. Before the failed-confirmation run, forget and pair again, then verify `status`. Install a second update. Prevent that new image from reaching Hermes on its first boot and wait for the five-minute rollback timer. Verify the watch boots the previously confirmed image. Verify that same phone reconnects and reads `status` without a new passkey.
   - With a bonded phone, verify that `set server`, `set token` and `wifi-setup` return errors and the original gateway stays connected. Confirm the USB console can still configure the gateway.
   - Cut power after the forget request is committed but before the host removes the bonds. Verify no phone can reconnect after restart, then run `phone forget` over USB and pair again.
   - Interrupt power after key storage but before pairing approval. Also cancel pairing and inject a peer deletion failure. After each restart, verify neither the rejected phone nor an existing phone can reconnect until USB `phone forget` succeeds and the owner pairs again.
   - Inject a local erase error after the RAM index changes. Confirm a same-boot reset retry fails. Restart, repeat the full reset over USB and verify credentials are absent after another restart.
9. **Coexistence:** Restore gateway settings and pair again after the reset tests. With a phone connected, a voice turn and its spoken reply play without new dropouts, and an OTA update still installs.
10. **Long run:** a phone connected for an hour of normal use, with no resets and stable free memory.

For a relay build, also record a manual reconnect with Wi-Fi associated but Hermes unreachable. Check that the phone opens a fresh channel and that late frames on the old channel have no effect. Restore reachability and check that the device switches to Wi-Fi after ten seconds of successful checks. Repeat with a turn interrupting the checks. Confirm that enrollment, token use and post-update verification require a direct connection.

Use this report format:

```text
Model / PCB revision:
Firmware commit and board configuration:
Phone model / OS / app used:
Image size and free memory, Bluetooth on and off:
Silence, pairing, wrong code, closed window:
Commands and long replies:
Wi-Fi setup over Bluetooth:
Reconnect after restart:
Refusal of an unpaired phone:
Forget / factory reset:
Voice and OTA with a phone connected:
One-hour run:
Failed or untested steps:
```

Attach the report to a pull request that includes the tested board configuration and adds Bluetooth to its row in the table above. The board's next release then ships with the link. A report for one board doesn't turn it on for another.

### Bluetooth relay network change test

With a token configured and a bonded phone connected, check that Bluetooth rejects `set link phone`. Save it over USB and restart. Verify that `get link` reports `phone`, `status.relay.link` reports `wifi` and Hermes connects directly. Disconnect Wi-Fi and confirm the watch stays offline. Restore Wi-Fi and confirm it reconnects directly. Repeat with a built-in token.

With a working phone relay in `auto`, switch between two Wi-Fi networks where the same Hermes hostname resolves to different addresses. Keep the old address accepting TCP and the new one unreachable. Check that the watch asks the resolver again and stays on the phone when the resolver returns the new address. Repeat with the original lookup still in flight at disconnect. Restore the new endpoint and verify that only successful checks on the new network count toward switching back.

### Bluetooth relay, first firmware (2026-12)

Waveshare ESP32-S3-Touch-AMOLED-2.06 at commit `0819555` (branch `ble-relay`). The phone was an iPhone running the GadgetBLESpike test app (Mercury branch `spike/gadget-ble`), already bonded to the watch. GadgetBLESpike reads the relay characteristic and opens the channel when the flag rises, but it doesn't speak the relay protocol. So each check stops at the watch's `open` frame.

- **Boot:** the log showed `hg.relay: relay channel server on PSM 0x0081` and `hg: online (paired)` over Wi-Fi. `status.relay` was `{"link":"auto","active":false,…}`. Image size: 2053 KB of the 4096 KB slot. `diag` showed internal memory at 47,235 bytes free, with a low of 20,488. After the relay checks the low was 16,588, still above the 8 KB limit.
- **Wi-Fi stays as it was:** 645 s online over Wi-Fi with the phone connected and the app open. No switch to the phone, `closes_total` stayed at 0, and there were no resets.
- **`link phone`, phone's Bluetooth off:** right away the phase was `no_network`, with `network down: phone unavailable`. After `set link auto` the watch was online over Wi-Fi again within 3 s.
- **`link phone`, app in the foreground:** the watch ended its Wi-Fi session (`moving to the phone`). The app logged `relay psm=0x0081 wanted=true`, then `l2cap open`, then `wanted=false`, and the watch logged `relay channel open (SDU 512)`. The app then received 74 bytes, the watch's `open` frame. GadgetBLESpike never answers with `opened`, so each session ended at the 10 s connect timeout. The watch retried with backoff on the same channel.
  - The plan expected a `decode` close caused by the app's one-byte `'B'` test byte. That didn't happen, and the firmware is right not to close: a single byte is less than the 4-byte frame header, so the decoder waits for more.
- **Wake with the phone locked:** the app closed the channel and the phone was locked. 13 s later the watch wanted the channel again, and the notification woke the app in the background: `[BG] relay … wanted=true`, `[BG] l2cap open`, `[BG] uplink rx 74 B`.
- **Back to `link auto`** after the phone checks: online over Wi-Fi at the end of the current reconnect wait, within 55 s.

Not verified yet:
- voice turns over the relay, which need Plan 4's Mercury bridge;
- Opus encode time (`encode_max_us` stays 0 until a mic frame crosses the relay);
- auto switching when Wi-Fi really fails;
- background behaviour with the real bridge;
- the memory low during a relayed turn with spoken audio.

Found during the check, for a follow-up:
- **`set link` waits out a reconnect delay that has already started**, up to 30 s, so it doesn't take effect at once.
- **`status.relay.last_error` mislabels the watch's own closes.** After the watch closes a session for a connect timeout, it reads `peer: device closed`, as if the phone had closed it.

### Bluetooth relay, end to end (2026-12-15)

Waveshare ESP32-S3-Touch-AMOLED-2.06 at firmware commit `c8eabdf` (branch `ble-relay`; build `e1fc39c6`), iPhone 17 Pro Max running Mercury at commit `154ce5b` (branch `gadget-relay`), Hermes with the gadget plugin's Homebrew libopus fix (#375). GadgetBLESpike was removed first. The watch's Hermes address was a LAN IP over `ws://`.

- **`link phone`, foreground:** `relay channel open`, then `hg: online (paired)`; `status.relay.active` true.
- **Voice turn:** works. Three faults had to be fixed first, each found on this hardware:
  - **The first relayed mic frame reset the watch** (`stack overflow in task main`): `opus_encode` needs about 28 KB of stack and ran on the app task with about 15 KB free. Fixed in `c8eabdf` (an `hg-opus` task with a 48 KB PSRAM stack; a relayed turn peaked at about 24 KB of it).
  - **Replies skipped and the session timed out:** the phone could send only about 6 KB/s (one 512-byte SDU per round trip at the 30 ms interval). On each connect Hermes sends the face and thumbnails (100+ KB), and Mercury queued everything, pongs included, in one FIFO, so the watch's ping timeout ended every session before the pictures finished; the queue's tail then reached the next session mid-frame (`decode: bad frame from the phone`). Fixed in Mercury `154ce5b` (whole frames, pings and pongs first, a finished session's frames dropped) and firmware `c8eabdf` (4096-byte SDU: about 25 KB/s; the face sync now takes about 17 s, once).
  - **Hermes sent PCM16** (48 KB/s at 24 kHz) because its standalone Python didn't find Homebrew's libopus: replies played at 0.52x real time with 82 underruns. Fixed in #375; with Opus (about 2.7 KB/s) replies play at 0.99x real time with 0 underruns.
- **Encode time:** `encode_max_us` reached 42,368 µs for a 40 ms frame (usually under 27 ms). No recording lost a frame, but the encoder has no headroom at complexity 2.
- **Memory:** internal free about 44 KB during relayed turns; `internal_min_free` 19,068 after the clean build's boot. PSRAM free about 3.5 MB.
- **Phone locked 15 minutes, then a turn:** works, 0 underruns, about 10 s from the end of speech to the end of the reply.
- **Kill Mercury mid-relay (`link phone`):** within 70 ms `relay channel closed`, `phone disconnected (531)`, `network down: phone unavailable`. Reopening Mercury: phone connected, and online through it 4.6 s later.
- **Auto switching** (watch blocked in UniFi, iPhone on Wi-Fi): online through the phone 11 s after Wi-Fi was lost; a turn there played at 0.99x. After unblocking, the watch rejoined Wi-Fi and left the phone 10.2 s later, while idle (`leaving the phone for Wi-Fi (idle)`), online over Wi-Fi 4.7 s after that. No switch during a turn.

Follow-up on `643dec7`: with a notification every five seconds, the contributor reported one 13-minute locked-phone run with a voice turn and no drops. Longer runs remain unverified.

Observations on `c8eabdf`:
- **While the phone is locked the channel drops about every 40 s** (`relay peer: channel closed`, 23 times in 15 minutes) and reopens about a second later, when the watch's flag wakes Mercury. Turns work, but a reply that spans a drop is cut off. Likely iOS suspending Mercury once its background task runs out.
- **The face sync competes with a turn** on the first connect: about 17 s of picture data before audio gets the link.
- **Mic Opus at complexity 2 is near real time** on the ESP32-S3 (see encode time).

## Tailnet

Reaching Hermes over a [Tailscale tailnet](tailnet.md) is off on every board. Turning it on adds TailTiny, a Tailscale client, to the image: about 119 KB of flash on the AMOLED-1.75C (measured with TailTiny 3.2.0: 1,760,592 → 1,882,528 bytes), four more tasks with 27 KB of internal-RAM stacks, and PSRAM while it syncs the tailnet's map. It needs a board with PSRAM. On the AMOLED-1.75C, the build leaves about 7% of the app slot free — under the 10% floor that shipped (non-tailnet) builds keep in `tools/check_size.py`. To unblock `pio run` and `-t upload` for experimental tailnet testing without altering `partitions.csv` (which would break OTA compatibility on already-flashed boards) or stripping TailTiny's logs while hardware reports are still coming in, `tools/pio_checks.py` passes `--min-free 5` when `CONFIG_HG_TAILNET=y` is set in the build's `sdkconfig` ([#329](https://github.com/Adolanium/hermes-gadget-sdk/issues/329)). Each board still turns it on in releases only after someone has checked it on that board.

To try it on a board, build it yourself with two changes, then flash over USB:

1. In `firmware/esp32/main/board.cpp`, set `b.tailnet = true;` in the board's section.
2. Append these lines to `firmware/esp32/boards/<board>/sdkconfig.defaults`:

   ```text
   # Tailnet (docs/hardware-validation.md#tailnet).
   CONFIG_HG_TAILNET=y
   CONFIG_LWIP_MAX_SOCKETS=16
   CONFIG_LWIP_SO_RCVBUF=y
   # Internal RAM: the relay's always-open TLS buffers in PSRAM.
   CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y
   # The relay's TLS handshake (about 3 s of CPU) on core 1, so the screen doesn't freeze.
   CONFIG_ML_TASK_DERP_CORE=1
   ```

Delete the generated `firmware/esp32/sdkconfig.<board>` before building, or the configuration check stops the build. A board with the flag but without these lines logs `this board enables the tailnet, but the build has no CONFIG_HG_TAILNET` and runs without it.

Check, with the Hermes host on the tailnet and its gadget plugin listening on its tailnet address:

1. **Join:** `set ts_key <key>`, `set server ws://<host tailnet IP>:8765/<path>` and `set tailnet on`. The screen shows *Joining tailnet*, then *Reaching Hermes over the tailnet*, then the device connects. The log shows `hg.tailnet: up: 100.x.y.z as <name>`, and the device is listed in the Tailscale admin console.
2. **Refusal:** with a used or revoked one-off key on a fresh device (after `factory-reset`), the screen shows *Tailnet: auth key rejected* and the device never connects.
3. **Away from home:** on a phone hotspot, the device reaches Ready, a voice turn gets a spoken reply, and `diag` shows `tailnet.hermes.path` (`direct` or `relay`).
4. **Wi-Fi changes:** moving between home Wi-Fi and the hotspot, the device reconnects through the tailnet without a restart.
5. **Restart:** after a restart, the device rejoins without a new key.
6. **OTA:** a `hermes gadget update` over the tailnet is kept (`hg.ota: kept the new firmware`).
7. **Off:** `set tailnet off` restarts the device, which then connects directly as before.
8. **Power:** on battery, idle for two hours each, with the tailnet on and off: compare the battery log. Record whether the screen-off doze still happens (`hg.power: awake after N s dozing`).
9. **Long run:** an hour of normal use, with no resets and stable free memory (`diag`).

Use this report format:

```text
Model / PCB revision:
Firmware commit (with the two changes above):
Tailnet (Tailscale or Headscale), key type and ACL:
Image size and free memory, tailnet on and off:
Join, refusal, restart:
Hotspot: Ready, voice, path (direct / relay):
Wi-Fi changes:
OTA over the tailnet:
Off:
Battery, tailnet on and off (idle hours, doze):
One-hour run:
Failed or untested steps:
```

Attach the report to a pull request that makes the two changes for that board and adds the tailnet to its row in the table above. Release images include it only once a board has such a report and someone other than their author has reviewed the changes to TailTiny's encryption and TLS code (`firmware/esp32/components/TAILTINY.md`, changes 2 to 4).

### AMOLED-1.75C with TailTiny 3.2.0

A check of the TailTiny 3.2.0 update on one board, not a full report in the format above.

- **Board:** the Waveshare ESP32-S3-Touch-AMOLED-1.75C from the [physical report](#waveshare-amoled-175c-physical-report).
- **Firmware:** `firmware/tailtiny-3.2.0` on `main` at `7168ea9`, with the two changes above (including `CONFIG_ML_TASK_DERP_CORE=1`), ESP-IDF 6.1 through PlatformIO; ELF SHA-256 `390f78982…`. Installed by OTA over the tailnet and kept. The image leaves 7% of the app slot free, under the 10% the build check asks for ([#329](https://github.com/Adolanium/hermes-gadget-sdk/issues/329)).
- **Network:** a phone hotspot, Tailscale's control server and relays, a key already stored on the board.
- **Screen while connecting:** five restarts, each watched. No freeze. The log shows the DERP task on core 1 and the relay's TLS handshake still taking 2.9 to 3.0 s. Before, with the task on core 0, the screen stood still for 2.6 to 2.9 s at every connect.
- **Connect:** in all five, `hg.tailnet: up` 12.7 to 17.7 s after boot and `online (paired)` 14.1 to 18.3 s after, with no failed connect or reset. `diag`: `tailnet.hermes.path` `direct`.
- **Voice turn (USB):** a 4.8 s recording with 0 frames lost. The reply played at 1.00x real time with 2 underruns (119 ms in all, the longest 79 ms) and 0 bytes dropped. TailTiny's task stacks had 2.0 to 3.5 KB free, as with 3.1.0. Internal RAM low point 25.9 KB, down from 41.4 KB at the 3.1.0 check; that image was built on an older `main`, so this doesn't separate TailTiny from the rest of 0.6.0.
- **Not run on this image:** the refusal, Wi-Fi changes, turning it off, the two-hour battery comparison and the one-hour run.

### AMOLED-1.75C with TailTiny 3.1.0

A check of the TailTiny 3.1.0 update ([#283](https://github.com/Adolanium/hermes-gadget-sdk/pull/283)) on one board, not a full report in the format above.

- **Board:** the Waveshare ESP32-S3-Touch-AMOLED-1.75C from the [physical report](#waveshare-amoled-175c-physical-report).
- **Firmware:** `firmware/tailtiny-3.1.0` at `9354e8f` (its TailTiny files are unchanged at `e24a3dc`) with the two changes above, ESP-IDF 6.1 through PlatformIO; ELF SHA-256 `1240d65c7…`. The light-sleep share comes from a second image: the same build plus local counters of the time spent in doze and in light sleep, which `main` doesn't have (ELF `3c4332ee6…`). Its TailTiny files are identical.
- **Network:** home Wi-Fi, Tailscale's control server and relays, a key already stored on the board.
- **Boot and registration:** `Keys loaded from NVS` (no new key needed), the Noise handshake, and registration in 88 ms. Then `DERP handshake complete` with `CONFIG_ML_DERP_VERIFY_CERT=y` and no certificate refused, `hg.tailnet: up`, and `online (paired)` 24.6 s after boot. `diag`: `tailnet.hermes.path` `direct`.
- **Voice turn (USB):** a 4.1 s recording with 0 frames lost. The reply played at 1.00x real time with one 16 ms underrun and 0 bytes dropped. Internal RAM low point 41.4 KB; TailTiny's task stacks had 2.0 to 3.5 KB free.
- **Idle on battery:** with the screen dark, 16 minutes on the update's image with a battery reading every 30 s (the longest step was 35 s) and no reconnect or reset. On the image with counters, 15 minutes all in doze, 12.7% of it in light sleep (114.7 s of 901.5 s, 6,629 wake-ups). An earlier image with TailTiny 3.0.2 and the patches this update drops spent 0 s in light sleep over 90 minutes on a phone hotspot. The networks differ, so this compares only roughly.
- **Not run on this image:** a relay path, the refusal, Wi-Fi changes, OTA over the tailnet, turning it off, the two-hour battery comparison and the one-hour run.

## M5Stack CoreS3 unknown touch firmware display check

- **Board:** owner-identified CoreS3 K128, ESP32-S3 rev v0.2, 16 MB flash and 8 MB PSRAM. Exact PCB revision not established. USB powered.
- **Firmware:** local candidate from commit `be85c7e03d48439360876acc64a7391e25c394f9`, based on upstream `36c916506f9c2c4a5f8d5d0c200ef779dfa13357`, built with ESP-IDF 6.1.0 and PlatformIO 6.2.0 / espressif32 8.0.0. App SHA-256: `278591905da7b3baece852b2278e96ff46dae8ac6fa05a523c6d60d92fc5fda0`. The app still reports version 0.5.0; the serial ELF prefix `ab0622bea429a9d6` matches this candidate, not the published release.
- **USB update:** app only at `0x20000`; esptool 5.3.0 verified the written data. Bootloader, partition table and NVS were not included in the write. The original full-flash backup is retained; restoration was not tested.
- **Before:** the official 0.5.0 image read touch firmware `0x05`, rejected it as an unknown panel revision and reported `display none`.
- **After:** direct LCD read-back returned `DD:7f CB:7f ID4:1342`, and the driver reported `ili9342c 320x240 ready`. This is positive LCD evidence, not an added `0x05 = C` alias.
- **Owner-confirmed physical checks:** setup screen visible, upright and complete. Swipe down closed the temporary Wi-Fi setup; holding the title opened settings; the menu scrolled at the touched positions. The owner later reported pink appearing blue/cyan: the initial general display confirmation did not establish correct colors.
- **Gateway and voice follow-up on the same firmware:** Wi-Fi setup completed from a PC through the board's temporary access point. The real Hermes Agent 0.23.0 gateway listed the device online and paired; it reconnected after a gateway restart. The owner confirmed a delivered display card, microphone capture through transcription and a displayed reply, then an audible spoken reply after enabling Gadget speech. TTS used the Italian `it-IT-DiegoNeural` voice. These are functional owner-confirmed results, not acoustic or timing measurements; speaker underruns were not recorded. The failed phone-browser setup was not diagnosed.
- **Revised candidate:** source tree `ac32602060251987f98d2983d1a2fe92513e8c0e`, based on upstream `987f0d222123927fb9790e200f534df6744dad90`. Tests run C/E identification through a register-aware GPIO double; the probe propagates ESP-IDF GPIO level/direction errors. A host test compiling the real CoreS3 board factory first failed because it inherited RGB; the profile now selects the BSP's BGR order, without changing inversion or pixel byte order. This candidate was built with the same toolchain and flashed app-only at `0x20000`; esptool verified the written data. App SHA-256: `2093f8d20c9e326c9b58f5b8e8064359b7dba444202b8489b0a6f973bbfdcdb6`. A separate serial diagnostic reported running ELF prefix `a33138d6306181c2`, matching the candidate, and `ili9342c`; the gateway listed the same device connected and paired.
- **Physical recheck on the revised candidate:** before the update, the owner confirmed red and blue were swapped in the native Display check. After the update, the owner explicitly confirmed the red/green/blue/white/black bands and Hermes's pink accent are correct, and completed the touch/menu and displayed/spoken-reply smoke recheck. The gateway also recorded the new voice transcript and assistant response. These are functional owner-reported observations, not calibrated color or acoustic measurements.
- **Startup checks on the revised candidate:** three USB reset cycles returned to the same running ELF identity, `ili9342c`, and a fresh paired gateway connection. The third cycle's first diagnostic SSH attempt failed; a diagnostic-only retry succeeded without repeating the reset command. The owner also completed one power-off/start cycle with USB disconnected: settings **Power off**, wait, hardware-button power-on, then Ready and the screen/color check without setup or re-pairing. The gateway confirmed the same device online and paired before a subsequent serial readback reconfirmed the ELF prefix. This is one owner-performed power-off/start check, not repeated cold-start qualification or an electrical measurement of panel power loss.
- **Not verified:** a physical E panel, calibrated colors, a full-screen touch-coordinate grid, repeated cold starts, brightness/sleep/wake, camera, OTA/rollback or long-run stability. Battery runtime/charging, recording/reply interruption, rejection of an unapproved device and deliberate Wi-Fi loss/recovery were not checked. The port remains experimental; this is a bounded display/touch, voice and startup check, not the full physical checklist.

## M5Stack CoreS3 speaker volume check

Reported by @james-see in [#289](https://github.com/Adolanium/hermes-gadget-sdk/issues/289). A check of the speaker gain on one board, not a full report in the format above.

- **Board:** M5Stack CoreS3 (K128), ILI9342C panel.
- **Before:** release 0.5.0. Replies at volume 100 sounded about a fifth of full volume, and the timer tone was weak. Playback itself was healthy: a 6.1 s reply played at 1.00x real time with 0 underruns and 0 bytes dropped, over Wi-Fi at −58 dBm.
- **After:** `main` built with ESP-IDF 6.1 (`espressif/idf:v6.1`) and the CoreS3 defaults, with the AW88298's `pa_gain` at 0, flashed with `esptool`. In a before-and-after hearing test, replies at 100 were properly loud, with no audible distortion or clipping over several replies, and the timer tone was louder in proportion. 20 and 100 were clearly apart. The device reconnected at once, kept its identity and pairing, and ran from `ota_0`.
- **Not checked:** a measured level, the default volume of 70 on its own, the `playback ended:` line after the change, a long reply at full volume on battery, and the rest of the checklist.

## M5Stack CoreS3 camera capture check

A check of the GC0308 camera port on one board, not a full report in the format above.

- **Board:** M5Stack CoreS3 (K128), ILI9342C panel.
- **Firmware:** `main` with the camera port, built with ESP-IDF 6.1 (`espressif/idf:v6.1`) and the CoreS3 defaults, flashed with `esptool` over USB.
- **Capture:** the gateway ran `camera.capture` and saved a 640×480 PNG (174,689 bytes) under `~/.hermes/gadgetpix/`. The image is upright, the colours are right (RGB byte order confirmed correct), and it is not mirrored: the frame shows a person at a desk, a shelf behind, and coloured LED lighting, matching the real scene.
- **Timing and memory:** the first capture after boot includes sensor init (rail enable + CAM_RST release) and answered at about 15 s of uptime. Three captures in a row on this build finished 3.3 s apart end-to-end each (capture + transfer + PNG), every one upright with correct colours and no reset or wedge across the sequence. `diag` before the first capture reported 6,280,412 PSRAM bytes free, and 5,665,884 after the third — the running camera holds the 640×480 frame in PSRAM (the port had never released it, by design).
- **During development:** the first init attempt panicked with an `IntegerDivideByZero` in `ll_cam_config` because `xclk_freq_hz` was left at 0 while the LCD_CAM divider needs the sensor's clock rate; setting it to 20 MHz fixed it.
- **Camera rail found:** the ribbon (camera + proximity) shares a 3.3 V rail this port never switched on — with ALDO3/BLDO1/BLDO2 off, the diag scan missed 0x21 and 0x23 entirely and the GC0308 ID read returned garbage (`ESP_ERR_NOT_SUPPORTED`); an instrumented run logged `0x90=8b` before, then `id=0x9b` right after setting ALDO3 (`0x94` = `0x1C`) and OR-ing `0x34` into `0x90`, matching esp-bsp's CoreS3 camera bring-up. `camera_power()` now sets those rails before its first reset pulse.
- **Not checked:** captures in low light against auto-exposure convergence, captures while a reply is playing, battery-powered capture, and the rest of the checklist.

## M5Stack CoreS3 camera mode check

The settings menu's **Camera** item — the live view, the countdown capture and
leaving (#294, PR 1) — on the same ILI9342C unit as the
[camera capture check](#m5stack-cores3-camera-capture-check). Run by the
contributor with the serial console (entry, capture and leaving by hand).

- **Firmware:** the `cores3-camera-mode` branch at commit `1bc96b7`, built with ESP-IDF 6.1
  (`espressif/idf:v6.1`) and the CoreS3 defaults, flashed over USB into the
  `ota_0` slot.
- **Entry:** the settings menu's **Camera** item, reached by touch (hold the
  title → drag to the item → tap) and with `camera` on the console; both open
  the live view. Opening starts the pipeline — the rails, the CAM_RST pulse
  and the driver — and the first frames flowed within about **270 ms** of the
  command (probe and init logs at 21.497–21.777 s of uptime). A board whose
  port has no camera, whose panel has no whole-panel framebuffer, or whose
  start failed keeps the item out of the menu.
- **Live view:** the VGA stream blitted straight into the panel rows between
  the bars at the app's ~10 fps cap. Frame-timing counters measured 10.0
  renders a second while the live view ran (`perf`'s renders; the preview's own
  frames flush outside the Ui's counted bands, so they appear as idle renders).
- **Mirroring:** the preview is **mirrored left-to-right** and the captured photo
  is not: the live view moves the way the hand aimed at it moves, and the
  capture — the held photo and the gateway's PNG — reads printed text the
  right way round. Checked by aiming by hand and comparing the capture.
- **Capture:** a tap starts the 3-2-1 countdown (a large number over the live
  view) and captures. The photo, scaled and centred, holds until the next tap
  (retake: the live view comes back first) or a swipe down. It is held in memory only:
  a retake or leaving the mode discards it, and nothing is saved or sent. `diag`'s free
  PSRAM: 6,280,372 bytes with the pipeline not running (boot idle — **the
  boot pays nothing for the camera**), 5,051,408 while the live view ran, and
  4,428,792 with the 614,400-byte photo held. Leaving returned to 6,280,388
  and a later start to 5,051,396 — every intermediate allocation comes back.
- **Leaving:** a swipe down exits at once; 60 s with no touch does too
  (`camera mode left after 60 s with no touch` in the log). Closing the mode —
  and, while the mode is closed, 60 s after the last `camera.capture` — stops the pipeline
  (`camera pipeline stopped` in the log at 60 s after the capture, tick-timed):
  the driver's frame buffers go back to PSRAM, the sensor is held in reset and
  the ribbon's supplies go off. The screen never dimmed while the live view
  ran.
- **Start/stop cycles:** two open/close cycles and two `camera.capture` calls
  spaced more than 60 s apart ran on this build: each start (mode open or
  capture) reached the first frame in about 270 ms, and the later stop returned
  the PSRAM to boot-idle (5,051,396 → 6,280,388 with the 60 s stop landed at
  exactly the capture's stamp + 60 s).
- **Residual:** the capture moment stalls the app task for about 100 ms (the
  614 KB copy and the photo's blit), so a touch inside that window can drop a
  sample or two. The preview never waits on the driver — every draw is gated on
  `esp_camera_available_frames()`, since `esp_camera_fb_get` blocks up to 4 s on
  an empty queue and starved the event queue (touch samples dropped, gestures
  missed) until it was gated. The AXP2101 keeps its registers across the ESP32's
  restarts, so rails left up by an interrupted stop stay up until the next
  start's `camera_power(true)` refreshes them (masked writes, no harm).
- **A driver finding:** switching the sensor to QVGA for the live view does not
  work on this driver — `esp32-camera` queues only frames as large as its fb
  allocation (`cam_hal: FB-SIZE: 153600 != 614400`, and no frame arrives), so
  the mode runs the VGA pipeline and blits it scaled instead of restarting or
  re-configuring frame sizes. The pipeline starts on demand and stops with the
  mode (or, with the mode closed, 60 s after the last capture); `camera.capture`
  reuses it as before.

## OpenGND S1 partial physical report

- **Board:** OpenGND S1 (SKU-01, ESP32-S3-WROOM-1U-N16R8 rev v0.2, 16 MB flash, 8 MB octal PSRAM)
- **Firmware:** `0.7.0` (`opengnd-s1`, ESP-IDF v6.1, base commit `5745de1fe0b46d78839cd107b67dd55bdbb30068` + PR #396 commit `4393d1c`, `elf_sha256: a556687f31311b89`)
- **Checked on hardware:**
  - Boot, PSRAM (8 MB, 4.85 MB free with 2.9 MB recording buffer), and `diag` over USB Serial/JTAG (`uptime_s: 3054`, zero crashes).
  - `NV3031A` 320×240 landscape display orientation, colours, and backlight.
  - `CST226SE` touch polling (`152,725` reads, `0` errors, `110` touch events), top quadrature encoder (`276` edges / `65` detents), knob push, `SW3`, and `SW4`.
  - I²C bus probe (`0x18` ES8311, `0x40` ES7210, `0x44` sensor, `0x5A` CST226SE), codec initialization (`es7210` + `es8311`), Wi-Fi STA join, Settings UI, calibrated battery voltage (`4056 mV` charging → `4136 mV` full), and `ognd_pwr_sup` supervisor task.
- **Not yet checked:** end-to-end voice turn against a live Hermes gateway and OTA update. Port remains **Experimental** until the full checklist is completed.

## Support labels

- **Experimental:** the port builds and passes automated checks, but no complete physical report is linked for that configuration.
- **Hardware verified:** a linked report identifies the exact revision and tested firmware, covers the checklist, and states any limitations.

A report for one model or revision does not verify another. Keep earlier reports when adding a new one so users can find the firmware and hardware combination they own. Update this page in the same pull request that adds a port or changes its verified capabilities.
