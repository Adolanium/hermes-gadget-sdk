# Set up a board

Install prebuilt firmware, connect Wi-Fi, and pair the board with your Hermes. The computer that flashes the board does not need Python or a compiler.

## 1. Check your board and cable

Have these ready:

- Chrome or Edge on a computer.
- A USB cable that carries data.
- A 2.4 GHz Wi-Fi network and its password.
- Your Hermes Agent computer, with its gateway running.

| Supported board | Controls and audio |
|---|---|
| [Waveshare ESP32-S3-LCD-1.54](hardware.md#waveshare-esp32-s3-lcd-154) | BOOT to talk, PLUS to cancel; onboard microphones and speaker |
| [Waveshare ESP32-S3-Touch-AMOLED-1.75](hardware.md#esp32-s3-touch-amoled-175) | Hold the screen to talk, swipe down to cancel; microphones and a speaker output |
| [Waveshare ESP32-S3-Touch-AMOLED-1.75C](hardware.md#esp32-s3-touch-amoled-175c) | Hold the screen to talk, swipe down to cancel; onboard microphones and speaker; experimental |
| [Waveshare ESP32-S3-Touch-AMOLED-2.06](hardware.md#esp32-s3-touch-amoled-206) | Hold the screen or BOOT to talk, swipe down to cancel; onboard microphones and speaker; experimental |
| [Espressif ESP32-S3-BOX](hardware.md#esp32-s3-box) | Hold the screen or BOOT to talk, swipe down to cancel; onboard microphones and speaker; experimental |
| [Espressif ESP32-S3-Korvo-2](hardware.md#esp32-s3-korvo-2) | Hold the screen to talk, swipe down to cancel; onboard microphones and speaker; needs the LCD sub-board; experimental |
| [LCDWIKI ES3C28P](hardware.md#lcdwiki-es3c28p) | Hold the screen or BOOT to talk, swipe down to cancel; onboard microphone and a speaker output; experimental; until a release includes it, [build it from source](hardware.md#lcdwiki-es3c28p) |
| [Espressif ESP32-S3-BOX-3](hardware.md#esp32-s3-box-3) | Hold the screen or BOOT to talk, swipe down to cancel; onboard microphones and speaker; experimental |
| [M5Stack CoreS3](hardware.md#m5stack-cores3) | Hold the screen to talk, swipe down to cancel; onboard audio and battery management; experimental |
| [ESP32-S3 breadboard build](hardware.md) | Wire the display, microphone, buttons, and optional speaker first |

Match the exact model printed on the board. For another model, read [Add a board](porting.md).

Read the [capability and verification table](hardware-validation.md). A firmware build does not replace testing on your board revision.

## 2. Prepare Hermes

Follow [Connect Hermes](connect-hermes.md#1-install-the-plugin) to install and enable the Gadget plugin. Keep the device URL from `hermes gadget info` ready. Its installer link fills the address in for you.

## 3. Install and connect

Open the [browser installer](https://adolanium.github.io/hermes-gadget-sdk/installer.html). Plug in the board and select its model. The next step shows the Hermes commands. If you completed them above, choose **Hermes is ready**.

1. Install the firmware. Keep the cable connected until the installer says it has finished.
2. Enter the Wi-Fi network, password, Hermes address, and device name.
3. Save the settings and watch the connection checks.
4. When a code appears, run `hermes gadget pair` on your Hermes computer and approve that device.

**You know it worked when:** Wi-Fi, Hermes, and pairing checks complete, and the device shows Ready. Hold TALK or the touchscreen, speak, and release. Speech needs the [Hermes audio configuration](connect-hermes.md#4-enable-speech).

## Manage an existing gadget

To change Wi-Fi or the Hermes address, use [phone setup](#set-up-wi-fi-with-your-phone) or connect USB and use the installer's **skip to Wi-Fi** option. Its firmware reinstall option can keep the existing settings.

To update firmware over the air, run this on the Hermes computer, replacing the name with your device's name or ID:

```bash
hermes gadget devices
hermes gadget update "Kitchen" --latest
```

`--latest` installs the newest release only on a device that runs an older version. A device on that version or a newer one, including a source build such as `0.4.0-12-gabc1234`, is left alone, and a device whose version can't be read is refused; `hermes gadget update "Kitchen" --latest --force` installs the release anyway. The plugin and the device both refuse an image built for another board, so a wrong `--board` or file cannot be installed. For a custom build, follow [Build and flash](hardware.md#build-and-flash). For USB configuration from the SDK checkout, install the serial extra with `python -m pip install -e ".[serial]"` and use `hermes-gadget provision --help`.

## Set up Wi-Fi with your phone

Phone setup configures a board that already runs the firmware. A board without a saved Wi-Fi network opens setup automatically at startup. To change an existing connection, open [device settings](using-gadget.md#device-settings-and-hardware-checks) and select **Wi-Fi setup**.

On ESP32-P4 boards, the setup name can come from the companion radio or the P4 chip. Use the name shown on the screen even if its suffix differs from the address on the board label.

1. Join the `Hermes-XXXX` network shown on the gadget. Enter its temporary password, also shown on the screen. Each setup session gets a new password. Where the screen has room, it also shows a QR code: point your phone's camera at it to join the network without typing, then continue with the next step.
2. Keep this network selected if your phone warns that it has no internet. Open `http://192.168.4.1` in the phone's browser.
3. Enter your 2.4 GHz network name, its password, and the device URL from `hermes gadget info`. Leave the password empty only for an open network.
4. Choose **Check connection and save** (**Save** when the gadget already has networks). The board allows up to 30 seconds to connect. If your phone disconnects during the check, rejoin the gadget's network and reload the page.
5. After the page reports success, reconnect your phone to its usual network. The gadget connects to Hermes; approve its pairing code if this is its first setup.

The board saves the new Wi-Fi credentials only after it receives an IP address on that network. A failed join keeps the previous settings. If a save fails or power is lost mid-save, the board keeps the previous network, gateway and tailnet settings together. Retry the submission or check storage over USB. If another phone submits a later attempt, reload the page to check the saved settings. The page also [manages the saved networks](#manage-saved-networks-on-your-phone). To do that over USB instead, run `hermes-gadget wifi add "<name>" --port <USB serial port>`, or use the console's `wifi` commands. [Saved Wi-Fi networks](hardware.md#saved-wi-fi-networks) shows both, and how to find the port. This check confirms Wi-Fi connectivity; Hermes must also be running at the address you entered. Pairing and device identity stay in place.

### Manage saved networks on your phone

When the gadget already has a saved network, the page lists them in the order the gadget prefers them, and says which is connected, in range, not in range or skipped, where the gadget knows. Nothing changes until you choose **Save**, and then everything on the page is saved together.

- **Order:** the arrows move a network up or down.
- **Forget** removes one. The last one can't be forgotten here; add its replacement first.
- **Add a network:** enter its name and password and choose **Add to list**. It goes last unless you tick **Put it first**. The gadget keeps up to five.
- **Join it now to check the password** makes the gadget join the network you added last before it saves, as in the steps above; if that fails, nothing is saved. Turn it off for a network that is out of range, such as a phone hotspot.
- **New password:** enter a saved network's name with the new password. Left empty, the saved password stays. For a network that no longer has a password, forget it and add it again.

After a save without a join, the page shows the saved list and setup stays open, so you can change more and save again. Close setup on the gadget when you are done. The gadget follows the new list from then on and joins no other network before, so the page keeps working even if you forget or move the network in use. If someone else changes the saved networks meanwhile, the page asks you to reload it.

The temporary network closes ten seconds after a successful connection check, after ten minutes, or when you press CANCEL or swipe down on the gadget. If the new network overlaps the setup subnet, setup closes immediately after saving and the phone may not show a success message. Setup uses a local page and needs no phone app. Saved Wi-Fi passwords are never sent back to the page. The temporary password is absent from diagnostics and is discarded when setup closes.

USB remains available if phone setup cannot connect. The console accepts `wifi-setup` to start it and show its temporary credentials, or `wifi-setup close` to cancel it. If the console reports that the network is still closing, the board keeps retrying. Restart it if the temporary network stays up. Use USB for networks that overlap the setup subnet `192.168.4.0/24` and for gateway access-token changes. Firmware supports open networks and WPA2-compatible personal networks; enterprise Wi-Fi is not supported. Raspberry Pi networking is configured in Raspberry Pi OS, not through this page.

## Get help

Open **Troubleshooting** in the browser installer. Under **Something else**, choose **Save a diagnostics report**. Attach the file to a [bug report](https://github.com/Adolanium/hermes-gadget-sdk/issues).

Taking the gadget away from home? See [Using Tailscale Funnel for remote access](tailscale-funnel.md): the funnel URL works as the Hermes address on any network, including a phone's personal hotspot. If Hermes is only reachable on your tailnet, firmware built with the experimental [tailnet support](tailnet.md) can join the tailnet itself.

Next: [Talk, type, and interrupt](using-gadget.md) or [troubleshooting](troubleshooting.md).
