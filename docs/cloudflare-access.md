# Remote access with Cloudflare Access

Use a Cloudflare Tunnel with Cloudflare Access to let a gadget reach Hermes from any network. Access turns away everything that doesn't carry your service token, before it reaches your Hermes computer. The gadget sends the token itself, so it needs no login page.

You need a domain on Cloudflare and firmware newer than 0.7.0. The gadget uses this one address everywhere, also at home, so at home it needs the internet too.

## Set up Cloudflare

First [connect Hermes](connect-hermes.md) and pair the gadget at home. Then, in the [Cloudflare dashboard](https://dash.cloudflare.com/) under **Zero Trust**:

1. **Create a service token.** Go to **Access controls** > **Service credentials** > **Service Tokens** and select **Create Service Token**. Make one for each gadget, so that you can remove a lost gadget without touching the others. For **Service Token Duration** choose the option that never expires (`forever` in Cloudflare's API and command line). The default is one year, and after that the gadget is refused until you renew the token.
2. **Copy the Client ID and the Client Secret.** Cloudflare shows the secret only once.
3. **Create the application.** Go to **Access controls** > **Applications**, select **Create new application** > **Self-hosted and private**, and add a public hostname used only for the gadget, such as `gadget.example.com`. Don't reuse the hostname of your Hermes dashboard: the tunnel sends it to the dashboard, which refuses the gadget with HTTP 403, and the gadget's token would open the dashboard too.
4. **Add one policy** with the action **Service Auth** that includes your service token. An **Allow** policy doesn't work: it asks for a login.
5. **Publish the gadget port through a [tunnel](https://developers.cloudflare.com/cloudflare-one/networks/connectors/cloudflare-tunnel/get-started/create-remote-tunnel/).** Route the hostname to `http://localhost:8765` on the Hermes computer. Publish only this port. The gadget has its own port, 8765 by default; `hermes gadget info` shows yours. It isn't the port of the Hermes dashboard that you open in a browser, 9119 by default, so an existing tunnel to the dashboard doesn't work for the gadget: add a hostname and a route for the gadget port.

Create the application before the tunnel route, so that the address is never open without it.

The gadget's address is `wss://`, your hostname and the path from `hermes gadget info`:

```text
wss://gadget.example.com/gadget
```

## Give the gadget the token

### Over USB

Connect the gadget to a computer with the [`hermes-gadget` tools](desktop.md) and run this with your USB port and address:

```bash
hermes-gadget provision --port /dev/cu.usbmodem101 --server wss://gadget.example.com/gadget --cf-access
```

`--port` is the USB serial port that the gadget is plugged into on this computer, not a network port. On a Mac, `ls /dev/cu.usbmodem*` lists it, for example `/dev/cu.usbmodem101`; the number can change when you plug it in again. On Linux it looks like `/dev/ttyACM0`, on Windows like `COM5`.

Paste the Client ID, then the Client Secret. Nothing is shown while you paste, and neither ends up in your shell history. A pasted `CF-Access-Client-Id:` in front of the value is fine.

The gadget tests the new address with the token for up to a minute. It saves both only when Hermes answers there. If Cloudflare refuses the token or nothing answers, the gadget goes back to its old address and token, and the command says why. The same happens if it loses power during the test.

### With your phone

Open [phone setup](setup-board.md#set-up-wi-fi-with-your-phone), enter the `wss://` address, and open **The address is behind Cloudflare Access** for the Client ID and Client Secret. The page checks the Wi-Fi. The gadget then tests the address as above, and its own screen says if the test failed. A gadget that had no address yet has nothing to go back to, so it saves the new one without the test.

## Replace, move or remove

- **New secret:** run the same command with the new secret. The old one stays until the new one works. When you rotate a secret in Cloudflare, choose a grace period, so that both work meanwhile.
- **Back to a local address:** `hermes-gadget provision --port /dev/cu.usbmodem101 --server ws://192.168.1.20:8765/gadget`. The token stays on the gadget, unused.
- **Remove the token:** `set cf_access` without a value on the [console](hardware.md#serial-console), or `factory-reset`.
- **Lost gadget:** delete its service token in Cloudflare.
- **Older firmware:** 0.7.0 and earlier don't know the token. Before you go back, move the gadget to a local address and remove the token: a factory reset on the older firmware would leave it in flash.

## What is accepted

| Value | Format |
|---|---|
| Client ID | 32 hex characters and `.access`. A domain after `.access` is accepted too |
| Client Secret | `cfast_` and 48 letters or digits, or the 64 hex characters of tokens made before 26 August 2026 |

## Security

- The token goes only to the host you entered it for, only over `wss://`, with the certificate checked. The gadget never follows a redirect.
- The token is stored unencrypted in the gadget's flash, like the Wi-Fi password: someone who has the gadget can read it. `get` masks it, and it is left out of logs, `status` and diagnostics reports. A `server` line that you type into a serial console yourself is visible as you type, so prefer the command above.
- Access is an extra door. Pairing still decides which gadgets Hermes answers.
- Cloudflare may pass the token's headers on to Hermes. Hermes doesn't log them normally, but a debug log of its WebSocket server contains them, so check such a log before you share it.
- The phone relay over Bluetooth is off while a token is in use, because the phone doesn't get the token.

## Fix a problem

| The gadget says | Do this |
|---|---|
| "CF Access 403: token/port?", also with 302 or 401 | **First check the port:** the tunnel must send this hostname to the gadget port (8765), not to the Hermes dashboard (9119), which answers 403 even when the token is right. **Then the token:** it must still exist and not have expired, and a **Service Auth** policy on this hostname must include it. With **Strict service token authentication** on, Access's authentication logs list each known token it refused |
| "The server refused the connection" with HTTP 502 or 530 | Access let the gadget through, but the tunnel or Hermes isn't running |
| "The server refused the connection (HTTP 404)" | The path is wrong. It is normally `/gadget` |
| "These look swapped", or "Not a Cloudflare Client Secret ... got 40 characters" | Copy the values again. The number shows how much arrived |

The gadget keeps trying, at most 30 seconds apart, so it comes back by itself once Cloudflare accepts it again.
