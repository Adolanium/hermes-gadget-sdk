# Hermes Gadget Protocol, version 1

This is the contract between a device and the gadget plugin running inside the Hermes gateway. The device side lives in `firmware/core` (C++) and the server side in `plugin/hub.py` (Python). Both test suites pin the same vectors, so the two sides cannot drift apart without a test failing.

## Transport

- One WebSocket per device: `ws://<hermes-host>:<port><path>`. The defaults are port `8765` and path `/gadget`. Run `hermes gadget info` on the host to print the exact URL.
- Use `wss://` when the plugin is configured with `tls_cert`/`tls_key`.
- Subprotocol: `hermes-gadget.v1`. Devices should offer it, and the server accepts connections that don't.
- **Text frames** carry UTF-8 JSON objects. Every object has a `"type"` field. Fields that aren't needed are omitted rather than sent as `null`.
- **Binary frames** carry media and start with a 4-byte header:

  | Offset | Size | Field                                 |
  |--------|------|---------------------------------------|
  | 0      | u8   | channel: `0x01` audio, `0x02` image, `0x03` firmware, `0x04` face |
  | 1      | u8   | stream id (from the matching `*.start` or `ota.offer`) |
  | 2      | u16 LE | sequence number (wraps)             |
  | 4      | ...  | payload                               |

  - Audio payload: mono PCM16, little-endian, at the rate announced by `audio.start`.
  - Image payload: RGB565, little-endian, row-major. Each chunk continues where the previous one stopped.
  - Firmware payload: the next bytes of the image; see [Firmware updates](#firmware-updates).
  - Face payload: a colour face's RGB565, as for images; see [Faces](#faces).

## Handshake

```
device                                   server
  | -- hello ------------------------------> |   identity, capabilities, actions
  | <------------------------- challenge --- |   nonce, enrolled?
  | -- auth -------------------------------> |   key (first contact) or HMAC
  | <--------------------------- welcome --- |   paired?, heartbeat
  | <------------- pairing (when unpaired) - |   code + approve command
  | <------------- paired (after approval) - |
```

### Identity

Each device generates a random 32-byte **device key** on first boot and keeps it in NVS. Its id is derived from the key:

```
device_id = "hg-" + hex(sha256(key))[0:16]
```

Because the id is derived from the key, nobody can claim another device's id without that device's key.

### `hello` (device → server)

```json
{"type": "hello", "proto": 1, "device_id": "hg-630dcd2966c43366",
 "name": "Kitchen Gadget", "board": "esp32s3-breadboard", "firmware": "0.1.0",
 "token": "<optional access token>",
 "caps": {
   "display": {"width": 320, "height": 240, "color": true, "charset": "latin1",
               "text_cols": 25, "text_rows": 8,
               "image": {"width": 320, "height": 196, "format": "rgb565"}},
   "mic": {"rate": 16000, "format": "pcm16"},
   "speaker": {"rate": 16000, "format": "pcm16"},
   "inputs": ["talk", "cancel", "up", "down"],
   "talk_mode": "hold",
   "profiles": true, "faces": 1},
 "profile": "ops",
 "actions": [{"name": "led.set", "description": "Set the status LED colour.",
              "params": {"type": "object", "properties": {"color": {"type": "string"}},
                         "required": ["color"]}}],
 "sensors": {"battery_pct": 87}}
```

- Every `caps` member is optional. A device without a speaker omits `speaker`, and the server then never sends it audio.
- `caps.speaker.formats` (`["pcm16", "opus"]`) lists the speaker audio formats the device decodes. `format` stays `"pcm16"` for servers that predate the list, and PCM16 is always accepted. See [Audio to the device](#audio-to-the-device).
- `caps.speaker.buffer_ms` (`4096`) is how much reply audio, in milliseconds, the device can hold before it plays it. The server then sends audio further ahead of real time, which keeps playback smooth on a link whose delay varies, such as a phone hotspot. It is optional: without it the server keeps its default lead. See [Audio to the device](#audio-to-the-device).
- `caps.ota` (`{"max_size": 2031616}`) means the device installs firmware updates over this connection, up to `max_size` bytes.
- `caps.card` (`{"v": 1, "items": 12, "qr": 287}`) means the device draws [structured cards](#structured-cards): lists, a progress bar and QR codes. `items` is how many list rows it keeps from one card. `qr` is the longest text, in bytes, that it draws as a code; a device that draws no codes leaves it out.
- `caps.choice` (`{"v": 1, "options": 6, "title_cols": 25, "title_lines": 4}`) means the device takes a [choice](#choices): a question with up to `options` answers, one of which the user picks. `title_cols` and `title_lines` are the room the question has: that many lines of that many characters. A device may leave them out.
- `caps.dashboard` (`{"v": 2, "rows": 6}`) means the device draws the [dashboard](#dashboard). `v` is the newest layout it draws: 1 is the list of sessions and tiles, and 2 adds [widgets](#widgets). `rows` is how many lines fit on its screen at once.
- `actions` is the device's tool manifest. Each action has a JSON-Schema `params` object and a `description` written for the model.
- `caps.interpret: 1` means the device draws [interpreter mode](#interpreter-mode).
- `caps.profiles: true` means the device can switch Hermes profiles (see [Profiles](#profiles)). `profile` is the profile it used last; it is omitted for `default`.
- `caps.faces: 1` means the device draws a face that the server sends for the profile answering it (see [Faces](#faces)). `caps.faces: {"v": 2, "px": 192}` means it also draws colour faces, at `px` pixels square (at most 256): the largest size its Ready screen draws the face at. Where Ready has less room, for example with a second caption line while the device offers profiles, the device scales the face down. `"frames": true` in that object means its colour faces also blink and talk. `"thumbs": 96` in that object means the device's profile grid also takes a thumbnail of each offered profile, 96 pixels square (16 to 128); see [Profile thumbnails](#profile-thumbnails). `face` is the `hash` of the face it holds from an earlier connection; it is omitted when it shows the mascot. `thumbs` (`{"ops": "9c1d0e2f3a4b5c6d"}`) names the thumbnails it holds from an earlier connection, profile id to `hash`; it is `{}` when it holds none, and omitted by a device without `caps.faces.thumbs`.
- `token` is required only when the host sets `GADGET_ACCESS_TOKEN`. A mismatch is rejected with error code `bad_token`.
- `display_sleeping: true` means the screen is dark as the device connects; it is omitted while the screen is lit. See [Screen sleep](#screen-sleep).

### `challenge` (server → device)

```json
{"type": "challenge", "nonce": "<base64 16 bytes>", "enrolled": true}
```

### `auth` (device → server)

- **First contact** (`enrolled: false`): `{"type": "auth", "key": "<base64 32-byte key>"}`. The server checks that the key hashes to `device_id`, then stores it. This is trust on first use: the key crosses the network exactly once.
- **Later connections** (`enrolled: true`): `{"type": "auth", "mac": "<base64 HMAC>"}`, where:

  ```
  mac = HMAC-SHA256(key, "hermes-gadget/v1|" + device_id + "|" + nonce)
  ```

If authentication fails, the server sends `{"type": "error", "code": "auth_failed", ...}` and closes the connection. A device that lost its key (factory reset) re-enrolls after the owner runs `hermes gadget forget <device_id>`.

### `welcome` (server → device)

```json
{"type": "welcome", "session": "3f2a9c1b7d4e", "paired": false, "heartbeat_s": 20, "server": "hermes", "proto": 1,
 "language": "es"}
```

`language` is optional: the language id Hermes uses (`"es"`, `"pt-br"`, `"zh-hant"`), from the plugin's `language` setting or else Hermes's own (`HERMES_LANGUAGE`, then `display.language`). A device whose `language` setting is `auto` shows its own text in it: the id itself if the firmware has it, else its primary subtag (`es-mx` as `es`), else English. Other devices ignore it, as does older firmware.

`paired` reports whether Hermes will accept messages from this device. Authorization is enforced by Hermes itself on every message; the flag only drives the device UI.

```json
{"type": "welcome", "session": "3f2a9c1b7d4e", "paired": true, "heartbeat_s": 20, "server": "hermes", "proto": 1,
 "profile": "ops", "profiles": [{"id": "default", "name": "Hermes"}, {"id": "ops", "name": "Ops"}]}
```

`profile` and `profiles` are present only when the device sent `caps.profiles` and the server offers profiles. The Hermes plugin offers the profiles a multiplexed gateway serves that `platforms.gadget.extra.profiles` lists (all of them for `all`), with `default` first; without that setting it offers none. The device keeps the first 32 entries of `profiles` and ignores the rest.

`face` is present only when the device named a face in `hello.face` and may keep it; see [Faces](#faces).

```json
{"type": "welcome", "session": "3f2a9c1b7d4e", "paired": true, "heartbeat_s": 20, "server": "hermes", "proto": 1,
 "name": "Fuchur"}
```

`name` is optional and goes only to a paired device: the name the device greets with in place of "Hermes" ("Hi, I'm Fuchur"). The Hermes plugin sends the display name of the default profile, else its Desktop Bots title (`ui_meta['hermes-bots'].title` in `profile.yaml`), normalized to NFC, adapted to the advertised display charset and limited to 24 characters. If neither name is available or the lookup takes longer than 200 ms, the device keeps its built-in greeting. For a device a gadget route sends to another profile, it is that profile's name, once that profile has approved the device. A device that switches profiles still gets the default profile's name here and greets another profile by its name in `profiles`. The device drops the name on `unpaired` and on a welcome without it; `paired` carries it again (see [Pairing](#pairing)). A renamed profile shows at the device's next connection. Older firmware ignores it.

### Pairing

| Message | Direction | Meaning |
|---|---|---|
| `{"type": "pairing", "code": "ABCD2345", "command": "hermes pairing approve gadget ABCD2345"}` | server → device | Show this code; the owner approves it on the Hermes host |
| `{"type": "paired"}` | server → device | Approved (no reconnect needed). `name`, when present, is the welcome's [`name`](#welcome-server--device), which an unpaired device didn't get |
| `{"type": "unpaired"}` | server → device | Approval was revoked |
| `{"type": "unpaired", "reason": "routed"}` | server → device | Refused, and no pairing code can let it in: a gateway route sends this device, which answers to the default profile, to another profile. The server sends it when the refusal starts, also to a device that is already unpaired, and after `welcome`, in place of a pairing code. The device drops any pairing code it showed and shows why until `paired`, `pairing`, a plain `unpaired` or the next `welcome`; for a reason it doesn't know, it shows the normal pairing screen, but `status` still reports it as `unpaired_reason` |

### Profiles

A Hermes gateway can serve several profiles (each with its own memory, personality, skills and model). A device that sends `caps.profiles: true` gets the profiles it may use in `welcome.profiles` and the one answering it in `welcome.profile`, and can switch:

| Message | Direction | Meaning |
|---|---|---|
| `{"type": "profile.select", "profile": "ops"}` | device → server | Ask to talk to another profile |
| `{"type": "profile", "profile": "ops"}` | server → device | The profile now answering this device; the device stores it and sends it as `hello.profile` next time |
| `{"type": "profile", "profile": "default", "error": "busy"}` | server → device | The request was refused; `profile` is unchanged. `error` is `unknown`, `busy` (a turn or question is pending), `unpaired` or `routed` |
| `{"type": "profiles", "profiles": [{"id": "default", "name": "Hermes"}, {"id": "ops", "name": "Ops"}]}` | server → device | The profiles the device may use changed since `welcome` (one created, deleted, parked or taken off the offer); the list replaces `welcome.profiles` |

The server sends `profiles` only to a device that sent `caps.profiles: true`, and only when that device's list changes; its entries are those of `welcome.profiles`. It doesn't change the profile answering the device: when that profile leaves the list, the server sends `profile` with `default` as well. A device that doesn't know `profiles` ignores it, as it ignores any unknown message type, and gets the new list at its next welcome. The reference firmware replaces its list and, if the profile grid is open, redraws it on the same page, or on the last page when the list got shorter; with no other profile left, the grid closes. The Hermes plugin compares each device's list with Hermes's profiles at every pairing check, every 2 seconds, so a profile made with `hermes profile create` or in Hermes Desktop shows on the device within a few seconds, without a reconnect or a gateway restart.

A refusal changes nothing on the device. `error` is `routed` when the server's configuration routes this device to a profile; such a device gets no `profiles` in `welcome`. The server may also send `profile` on its own, for example `default` after the device's approval is revoked. A device that does not send `caps.profiles` keeps the gateway's existing routing (normally the default profile).

### Faces

A device that sends `caps.faces` can show each profile with its own face instead of the built-in mascot. A one-colour face is one message:

```json
{"type": "face", "profile": "ops", "hash": "3f2a91c0d4e5b6a7", "bits": "<base64 26612 bytes>"}
```

| Field | Meaning |
|---|---|
| `profile` | The device's own profile: the last `profile` or `welcome.profile` it got, else the `hello.profile` it sent (`default` without one). The face is that of the profile answering the device, which a gadget route can make another one |
| `hash` | Names this face. The device sends it back as `hello.face` |
| `bits` | The face. Without `bits` (and `hash`), the device shows the mascot again |

`bits` holds the three frames (idle, blink, talk) at each of the four sizes (64, 96, 144 and 192 px), smallest size first and idle first within a size: 26,592 bytes in the [layout of the built-in mascot](faces.md#how-it-works). Ten little-endian int16 effect anchors follow, in thousandths of the drawn size: the listening waves' x and y, the speaking waves' x and y, the thinking dots' x and y, the first and last row a blink changes, and the first and last row talking changes. Each anchor is 0 to 1000, and each pair of rows has the first at or above the last. A device ignores a face of any other length, or with an anchor out of range, and shows the mascot.

- The server sends `face` after `welcome`, after each `profile` that is not a refusal, and after `paired` and `unpaired`. An unpaired device gets the mascot: on `unpaired`, or a `welcome` with `paired: false`, the device drops its face, and it ignores `face` until it is paired again.
- The device keeps its face in memory, through reconnects, while `welcome.face` names it. Before the welcome, the server looks up the `hash` of the face it would send for the profile answering the device, and names the held face only when it has that hash, so an unchanged face stays through reconnects and server restarts and is not sent again. The Hermes plugin names a face file by its bytes and an avatar by its picture's bytes, so the lookup reads one file and converts nothing; one that takes longer than 1.5 s counts as no match. The face itself is made and sent after the welcome. A welcome that does not name the held face, after a new gadget route, a changed face or from a server without faces, makes the device drop it, as does a welcome with `paired: false`.
- The device also drops its face after a `profile` that names another profile. Either way it shows the mascot until the next `face` arrives, never the previous profile's face. It ignores a `face`, with or without `bits`, whose `profile` is not its own, as the table defines it.
- The server sends nothing when the device already has the right face: when the welcome named it, or when the device shows the mascot and the profile has no face.
- A device without `caps.faces` gets no `face` messages. The reference firmware sends `caps.faces` only on boards with PSRAM: a face takes about 27 KB, and its message about 36 KB more while it arrives.

A device that sends `caps.faces: {"v": 2, "px": N}` also takes a still colour face, `N` pixels square, sent like an image:

| Message | Meaning |
|---|---|
| `{"type": "face.start", "stream": 9, "profile": "ops", "hash": "11f58ca2bca107e6", "width": 192, "height": 192, "format": "rgb565", "anchors": [620, 300, 500, 620, 820, 110, 370, 430, 521, 719]}` | A colour face begins; its pixels follow on binary channel 4, on `stream`, then `face.end` |
| `{"type": "face.end", "stream": 9}` | End of the face's pixels |

`profile` and `hash` mean what they mean in `face`. `width` and `height` are the device's `px`. The pixels are `px * px` RGB565 values, little-endian and row-major, in chunks of up to 4096 bytes whose sequence numbers count up from 0. `0x0000` is transparent: the device leaves its background there. `anchors` are the ten effect anchors of a one-colour face, in the same order and range.

A device with `"frames": true` also takes a colour face that blinks and talks. Its `face.start` adds `"blink": [y, rows]`, `"talk": [y, rows]`, or both: the first row and the number of rows that the blink or talk frame changes. After the `px * px` pixels of the idle picture come `rows * px` pixels of the blink band, then those of the talk band, in the same format. A frame draws the idle picture with its band laid over rows `y` to `y + rows - 1`. Each band is two whole numbers with `rows` at least 1 and `y + rows` at most `px`, and the two together have at most `px / 2` rows (rounded down). A frame without a band stays still. The device blinks for 2 of every 45 frames (100 ms each) and, while it speaks, switches between idle and talk every 200 ms, as it does with the mascot.

- A `face.start` makes the device drop the face it holds, as `face` does, and show the mascot until `face.end` brings the whole new face. The device ignores a `face.start` for another profile or while unpaired, as it ignores `face`.
- The device ignores a `face.start` with another size, another `format`, a `hash` that is empty or longer than 64 characters, anchors that are not ten integers in range, or a band it has no room for or that breaks the rules above, and shows the mascot. It drops a face whose chunks skip a sequence number or bring more than `(px + rows of both bands) * px * 2` bytes, or whose `face.end` comes before them all, or that a reconnect, a profile switch, `unpaired` or another face interrupts.
- Everything else is as for `face`: the hash, `hello.face` and `welcome.face` keep an unchanged colour face through reconnects, and `face` without `bits` brings the mascot back. A v2 device takes one-colour faces too: a profile's face file is sent as `face`.
- The reference firmware sets the face's memory aside at start-up, after the framebuffer, on boards with PSRAM, and sends `"v": 2` only when that worked. It asks for room for `px / 2` band rows as well (36 KB at 192 px) and sends `"frames": true` only when it got it; otherwise it sets aside the picture alone. A server that predates colour faces compares `caps.faces` with 1, so it sends such a device no faces at all.

The Hermes plugin sends a profile's `gadget-face.bin`, or else the profile's Hermes avatar made into a still face: in colour where the device draws colour faces, with the avatar's blink and talk pictures where it takes frames. See [Faces](faces.md#a-face-for-each-hermes-profile).

### Profile thumbnails

A device that sends `caps.faces.thumbs: N` shows each profile in its [profile grid](#profiles) with a picture, `N` pixels square, instead of the profile's initial. The server sends one for each profile in `welcome.profiles` that has a face, like a colour face but for any offered profile:

| Message | Meaning |
|---|---|
| `{"type": "face.thumb.start", "stream": 12, "profile": "ops", "hash": "9c1d0e2f3a4b5c6d", "width": 96, "height": 96, "format": "rgb565"}` | A thumbnail begins; its pixels follow on binary channel 4, on `stream`, then `face.thumb.end` |
| `{"type": "face.thumb.end", "stream": 12}` | End of the thumbnail's pixels |
| `{"type": "face.thumb", "profile": "ops"}` | `ops` has no picture any more: the device shows its initial again |

- The pixels are `N * N` RGB565 values, as for a colour face: little-endian, row-major, `0x0000` transparent, in chunks of up to 4096 bytes whose sequence numbers count up from 0. They share channel 4 with colour faces; `stream` tells them apart, so a thumbnail and a face may arrive at the same time.
- `hash` names the thumbnail. The device keeps its thumbnails in memory through reconnects and names them in `hello.thumbs`; the server sends a profile's thumbnail only when its hash differs from the one the device named, or from the one it sent on this connection, so a reconnect sends nothing that did not change. A new thumbnail replaces only that profile's; the device shows the initial while its pixels arrive.
- The device keeps a thumbnail only while it is paired and the profile is offered: a `welcome` that does not list the profile, a `welcome` with `paired: false` and `unpaired` drop it, and the server then forgets the hash too.
- The device ignores a `face.thumb.start` for a profile the welcome did not offer, with another size or `format`, or a `hash` that is empty or longer than 64 characters, while unpaired, and a thumbnail whose chunks skip a sequence number or bring more than `N * N * 2` bytes; one whose `face.thumb.end` comes early is dropped.
- The current profile's own colour or one-colour face, when the device holds one, shows in its cell instead of its thumbnail.
- The reference firmware sends `caps.faces.thumbs` only on boards with the profile grid, a touchscreen or UP and DOWN keys, and colour faces (so PSRAM). At start-up it sets aside room for 32 thumbnails at the size of the largest icon its grid draws, at most 128 px (1 MB); without room it tries smaller sizes down to 32 px, and without room for those sends no `thumbs`. A server that predates thumbnails ignores `caps.faces.thumbs` and `hello.thumbs`, and the grid shows initials.

The Hermes plugin makes a profile's thumbnail from its `gadget-face.bin` (the idle picture, in the colour the device draws one-colour faces in) or else its Hermes avatar in colour. It looks again at each pairing check, every 2 seconds: see [Faces](faces.md#thumbnails-in-the-profile-grid).

## Conversation

### Device → server

| Message | Meaning |
|---|---|
| `{"type": "text", "id": "t3", "text": "..."}` | A typed message (keyboards, simulator, serial `say`) |
| `{"type": "audio.start", "id": "a4", "stream": 4, "rate": 16000, "format": "pcm16", "mode": "hold"}` | An utterance begins; binary audio frames follow on `stream` |
| `{"type": "audio.end", "id": "a4", "stream": 4, "duration_ms": 2100}` | Utterance complete; the server turns it into a WAV voice message |
| `{"type": "audio.cancel", "id": "a4", "stream": 4, "reason": "too short"}` | Discard the utterance |
| `{"type": "cancel"}` | Stop the current turn (Hermes `/stop`). With no turn running it only stops the reply audio the server is still sending, and no `/stop` is sent |
| `{"type": "session.new"}` | Start a fresh conversation (Hermes `/new`). The reference firmware sends it when CANCEL is held for 2 s |
| `{"type": "interpret.flip"}`, `{"type": "interpret.stop"}` | Switch who speaks next, or leave the mode; see [Interpreter mode](#interpreter-mode). In the mode, `text` and `audio.start` carry `"interpret": true` |
| `{"type": "prompt.reply", "id": "q1", "answer": "yes"}` | The answer (`yes` or `no`) to a `prompt` |
| `{"type": "choice.reply", "id": "c1", "index": 1}` | The answer to a `choice`: the picked option, counted from 0. `{"type": "choice.reply", "id": "c1", "cancelled": true}` when the user cancelled; see [Choices](#choices) |

- Utterances shorter than 0.25 s are dropped with a `notice`, and the server then sends a `turn.end` with an empty `turn` and outcome `cancelled`, so the device stops waiting.
- A device may send a recording again after a lost connection, on the new connection and on a new `stream`, with the same `id`. Its `audio.start` then carries `"resent": 1` (how many times it was sent again) and `"age_ms"` (how long ago the recording began). Its frames arrive faster than real time. A server assembles an utterance by stream whatever the pace, so these fields are informational: the reference hub logs them, and older hubs ignore them.
- The server caps an utterance at `max_utterance_s` (60 s by default).

### Server → device

| Message | Meaning |
|---|---|
| `{"type": "turn.start", "turn": "..."}` | Hermes started working on a message |
| `{"type": "transcript", "text": "..."}` | What speech-to-text heard |
| `{"type": "status", "text": "Searching the web"}` | Live working-state phrase (empty clears it) |
| `{"type": "reply.delta", "turn": "...", "text": "partial..."}` | Streaming preview; `text` is cumulative |
| `{"type": "reply", "turn": "...", "text": "...", "interim": true}` | A reply. With `interim`, it is progress commentary rather than the answer |
| `{"type": "turn.end", "turn": "...", "outcome": "success\|failure\|cancelled"}` | The turn is over. An empty `turn` ends whatever the device is waiting for; the server sends one, as `cancelled`, after dropping a too-short utterance |
| `{"type": "notice", "text": "...", "ttl_s": 8}` | Transient one-line message |
| `{"type": "prompt", "id": "q1", "title": "Confirm /new", "text": "...", "ttl_s": 300}` | A yes/no question; see [Questions](#questions) |
| `{"type": "prompt.close", "id": "q1"}` | The question was withdrawn (timed out or answered elsewhere) |
| `{"type": "choice", "id": "c1", "title": "Which list?", "options": ["Groceries", "Hardware"], "ttl_s": 60}` | A question with a few answers to pick from; see [Choices](#choices) |
| `{"type": "choice.close", "id": "c1"}` | The choice was withdrawn |
| `{"type": "interpret", "on": true, "label": "ES > EN"}` | The device interprets between two languages; see [Interpreter mode](#interpreter-mode) |
| `{"type": "error", "code": "...", "message": "..."}` | Protocol or auth error; the server usually closes the connection next |

Reply text is already shaped for the device: Markdown is stripped and the text is folded to what its `charset` draws. `"ascii"` gets printable ASCII only. `"latin1"` gets ASCII and Latin-1 (U+00A1 to U+00FF, so accented letters, ¿ ¡ and the like), with no-break spaces as plain spaces; anything else is folded to the nearest letter or dropped. Text is UTF-8 either way, and devices render it as-is. The reference firmware reports `"latin1-cyrillic"`: its font also has the Russian alphabet (U+0410 to U+044F, Ё and ё), which that charset keeps on top of `"latin1"`; other Cyrillic letters are folded or dropped as other scripts are. Firmware from before that reports `"latin1"`, and older firmware still `"ascii"`. A plugin older than `latin1-cyrillic` does not know it and leaves the text unfolded: Russian then shows, but typographic quotes, dashes and emoji that it would have folded draw as `?`. Update the plugin before the firmware. Firmware built with the Chinese font (`HG_CJK_FONT`, [cjk.md](cjk.md)) reports `"cjk"`: Latin-1 plus Chinese, Japanese kana, Korean and fullwidth characters are kept, and the rest folds as for `"latin1"`.

### Audio to the device

```json
{"type": "audio.start", "stream": 7, "rate": 16000, "format": "pcm16", "turn": "..."}
```

1. The server sends `audio.start`.
2. Binary channel-1 frames follow, about 40 ms each.
3. `{"type": "audio.end", "stream": 7}` marks normal completion; `{"type": "audio.abort", "stream": 7}` means stop now.

`format` is `"pcm16"` (little-endian mono samples) unless the device lists `"opus"` in `caps.speaker.formats`: then the server may send `"opus"`, and each binary frame carries one Opus packet (mono, at `rate`, one 40 ms frame; the last frame of a reply is padded with silence). The plugin sends Opus at 24 kbps when the host has libopus, about a tenth of PCM16 at 16 kHz, and falls back to PCM16 without it.

The server resamples to the device's declared speaker rate. It also paces frames to real time, at most half of `caps.speaker.buffer_ms` ahead, and never less than 0.5 s or more than 3 s. A device that doesn't announce its buffer gets the 0.5 s lead, so a jitter buffer of about 1 s is enough for it. A new `audio.start` replaces the stream that is playing. The same stream carries audio the agent plays with `gadget_play`, which can last an hour: `seq` wraps at 65536 and the device does not check it. When the device starts a recording (`audio.start` from the device), the server stops the stream it was sending, with `audio.abort`.

### Display

| Message | Meaning |
|---|---|
| `{"type": "display", "title": "Shopping", "body": "Milk, eggs, bread", "ttl_s": 15}` | Show a card; `ttl_s: 0` keeps it until dismissed |
| `{"type": "image.start", "stream": 9, "width": 196, "height": 196, "format": "rgb565", "ttl_s": 30}` | Image rows follow on binary channel 2, then `image.end` |
| `{"type": "image.end", "stream": 9}` | End of image data |

The server fits images inside `caps.display.image` before sending them, so devices never decode JPEG or PNG. A device that can't show images (such as a board whose framebuffer holds only a band of rows) leaves `image` out of `caps.display`.

#### Structured cards

A device that sends `caps.card` also takes these optional fields in `display`:

```json
{"type": "display", "id": "build", "title": "Build", "body": "Compiling", "ttl_s": 0,
 "items": ["core", "simulator"], "progress": 40}
```

| Field | Meaning |
|---|---|
| `items` | List rows, shown one line each after the body. The device keeps the first `caps.card.items` and cuts a row that is longer than its line |
| `progress` | A progress bar, 0 to 100; other numbers are held to that range |
| `qr` | Text the device draws as a QR code, in the content area, with `body` as a caption where it fits. The device draws the code only: `items` are not shown with it, and `progress` is a thin bar above it, so the code is as large with a bar as without |
| `id` | Names the card. A `display` with the `id` of the card on screen replaces it in place: the reader keeps their place in a long list. Any other `display` starts a new card from its top |

- Text is shaped like replies: folded to the device's `charset`, and each row is one line of at most `text_cols` less 2 characters, the room a row has after its bullet. `qr` is sent exactly as given.
- The server sends these fields only to a device with `caps.card`. Any other device gets the same content as a plain card: a text bar for the progress (`[####------] 40%`), the body, one `* ` line for each item and the code's text. A `qr` longer than `caps.card.qr` bytes is sent as text in `body` too. So older firmware and other clients show everything, in words.
- A device that gets a `qr` it cannot draw (it does not encode, or it does not fit the screen) shows its text after the body.
- The reference firmware encodes a code at medium error correction, up to version 12 (287 bytes). It draws a module at 3 pixels or more with a four-module quiet zone, or at 2 pixels with a two-module quiet zone where that is all that fits, and announces in `caps.card.qr` the largest code that fits its screen that way: 84 bytes on a 240x135 panel.
- A structured card waits while the screen is dark, as any card does; see [Screen sleep](#screen-sleep).

### Screen sleep

A device whose screen goes dark (a timeout, the power key, or lying face down) tells the server, and the server holds back screen updates until the screen lights up again. This saves the radio time and the screen wake-ups that cards and images would otherwise cost while nobody is looking.

- The device sends `{"type": "state", "display_sleeping": true}` when the screen goes dark and `{"type": "state", "display_sleeping": false}` when it lights up. Only changes are sent, as they happen, without the rate limit sensor readings have. A device that connects in the dark says so in `hello` instead.
- While the screen is dark the server keeps the latest `display` card or image (a newer one replaces an older one, as it would on screen), the latest `status` phrase and the latest `dashboard`, and sends none of them.
- When the screen lights up, the server sends the held `status` phrase, then the held `dashboard`, then the held card or image. A card or image with a `ttl_s` keeps only the time it has left, counted from when it was sent, and one whose time ran out is dropped. A held status phrase is dropped when its turn ends. A held dashboard is dropped when a newer one goes out first, and is not sent to a device that is unpaired or that reconnects without `caps.dashboard`, or with a `caps.dashboard.v` below the held one's `v`.
- What is held survives a reconnect: it goes out once the device connects with its screen lit.
- Everything else is sent at once: `prompt` and `prompt.close`, `choice` and `choice.close`, `pairing`, turns, transcripts, replies, audio, `notice`, actions and firmware updates. A question or a reply still lights the screen, except while the device lies face down: then it waits for the device to be turned over.
- A device that never sends `display_sleeping` counts as lit, so nothing is held back for it.

### Dashboard

A device that advertises `caps.dashboard` gets a live summary of Hermes: the agent's sessions, and status tiles the owner sets on the host (`hermes gadget tile`). Each message is a complete snapshot that replaces the last one:

```json
{"type": "dashboard", "v": 1,
 "sessions": [{"id": "3f2a", "label": "telegram 3f2a", "state": "busy"},
              {"id": "91c0", "label": "cli 91c0", "state": "waiting"}],
 "tiles": [{"id": "nas", "label": "NAS", "value": "up", "state": "ok"}]}
```

| Field | Meaning |
|---|---|
| `v` | Layout version. The server sends each device the newest layout that both know: its `caps.dashboard.v` or the server's own, whichever is lower. A device ignores a dashboard whose `v` is newer than the one it advertised |
| `sessions[].state` | `idle`, `busy` (a turn is running) or `waiting` (the turn waits for the user to approve a command) |
| `sessions[].label` | Text to show: the platform and the end of the session id |
| `tiles[].label`, `tiles[].value` | Text to show for a tile |
| `tiles[].state` | `ok`, `warn` or `bad`; omitted for a neutral tile |
| `id` | Stable within the snapshot; devices may ignore it |

- Text is shaped like replies: folded to the device's `charset` and cut to its `text_cols`. Waiting sessions come first, then busy ones, then idle ones; at most 8 sessions and 8 tiles.
- The server sends a dashboard when a paired device connects, and again only when something in it changes. An unpaired device gets none.
- A dashboard is data, not a screen takeover: the device keeps showing what it showed. The reference firmware opens it with CANCEL (a swipe down on touch boards) on the idle screen and closes it with CANCEL again. Talking, a question, a card or an image take the screen over. It forgets the dashboard when the connection drops, and the next connection sends it again.
- While the screen is dark, only the latest dashboard is kept; see [Screen sleep](#screen-sleep).

#### Widgets

Layout 2 adds `widgets` to the same message: full-screen pages of data that the owner or the agent sets on the host (`hermes gadget widget`, the `gadget_widget` tool). The device needs no network access for them; every value comes from the host.

```json
{"type": "dashboard", "v": 2, "sessions": [], "tiles": [],
 "widgets": [{"id": "office", "kind": "value", "label": "Office", "value": "21.5", "unit": "C", "state": "ok"},
             {"id": "backup", "kind": "progress", "label": "Backup", "percent": 62},
             {"id": "today", "kind": "list", "label": "Today", "items": ["09:00 Standup", "11:30 Dentist"]},
             {"id": "playing", "kind": "headline", "label": "Now playing", "title": "Blue in Green", "text": "Miles Davis"}]}
```

| `kind` | Fields | What the device draws |
|---|---|---|
| `value` | `value`, optional `unit` | The value as large as fits, the unit beside it |
| `progress` | `percent`, a whole number from 0 to 100 | The percentage over a bar |
| `list` | `items`, up to 4 strings | One item per line |
| `headline` | `title`, optional `text` | The title large, the text under it |

- Every widget has a `label`, a small heading, and may have a `state`: `ok`, `warn` or `bad`. The state colours the value, the bar or the title green, yellow or red; a list ignores it.
- At most 8 widgets, in the order the host set them. Text is shaped like the rest of the dashboard, and the device cuts what still doesn't fit its screen.
- `widgets` is part of the snapshot: a message without it, or with an empty list, removes the widgets the device held. A device skips a widget whose `kind` it doesn't know, and one with nothing to draw: a `value` without a `value`, a `progress` whose `percent` is not a number, a `list` without a text item, a `headline` without a `title`. The reference firmware keeps 64 characters of each text.
- A device that advertises `caps.dashboard.v` 1 gets a layout 1 message. The server adds each widget to `tiles` as one line (the value and unit, the percentage, the first list item or the title) while fewer than 8 tiles are in use, so older firmware shows the same data on its list.
- Widgets are data, like the rest of the dashboard: they never take the screen. The reference firmware asks for layout 2 only on boards that can page widgets (a touchscreen, Up and Down buttons, or a knob). From the idle screen, Down or a swipe from left to right opens the first widget; the same again shows the next, and past the last one the idle screen returns. Up or a swipe from right to left goes back. CANCEL closes them. A turn or a reply closes them too, so that it is shown.
- The screen-sleep rules apply unchanged: the held dashboard carries its widgets, and a held layout 2 dashboard is not sent to a connection that advertises only layout 1.

### Questions

Hermes asks before some actions: destructive commands such as `/new`, a costly model switch, or a dangerous shell command the agent wants to run. The server turns each one into a `prompt`:

- The device shows the title and text with two answers. The reference firmware maps TALK to yes and CANCEL to no, and ignores presses in the first 0.6 s so a press meant for something else doesn't answer it.
- The device answers with `prompt.reply` exactly once, or not at all if the question expires (`ttl_s`, when present) or is withdrawn with `prompt.close`. A command approval carries Hermes's approval timeout (`approvals.timeout`, 300 s by default) as its `ttl_s`.
- The server sends one question at a time. A question asked while a device was offline is sent again when it reconnects.
- Text is shaped like replies: short, plain and already folded to the device's charset. A dangerous-command approval is the exception: its text is the command as it will run, unchanged, or a notice to approve on the host when the command doesn't fit one line of `text_cols`, less two columns, as-is. The server ignores a yes to that notice.

#### Choices

A device that sends `caps.choice` also takes a question with a few answers. The agent asks it, through the plugin's `gadget_ask` tool; Hermes's own confirmations stay yes/no `prompt` messages.

```json
{"type": "choice", "id": "c1", "title": "Which list?", "options": ["Groceries", "Hardware", "Pharmacy"], "ttl_s": 60}
```

- `options` has 2 to `caps.choice.options` answers, each one line, shaped like replies. A device ignores a choice with fewer than 2, or with an option that is not a string, and keeps the first `caps.choice.options` of a longer list, so an `index` always counts in the list as it was sent.
- `title` is the question, one line of text. The device shows it whole in up to `caps.choice.title_lines` lines of `title_cols` characters; the server cuts a longer one to fit, ending in `...`. The reference firmware puts a question that fits its header there, and wraps a longer one above the answers, in up to four lines and never so many that fewer than two answers stay on screen.
- The device answers exactly once with `choice.reply`: `index`, the picked option counted from 0, or `cancelled: true`. It sends nothing when the choice expires (`ttl_s`, when present) or is withdrawn with `choice.close`.
- The server sends one choice at a time to a device and ignores a reply whose `id` is not the choice it is waiting on or whose `index` is not one of its options. When nobody answers in time it sends `choice.close`. A choice ends when the connection drops; it is not asked again.
- A choice is sent at once and lights the screen, like a question. A `prompt` that arrives meanwhile is shown first; the choice comes back when it is answered.
- A server sends `choice` only to a device with `caps.choice`. The Hermes plugin shows any other device the options as a numbered plain card and tells the agent to ask for the answer by voice.
- The reference firmware shows the answers as a list and ignores presses in the first 0.6 s after the list comes to the front: when it arrives, and again when it comes back from under a question, a recording or a battery alert. A choice, like a question, closes the profile grid.
  - a touchscreen: a tap on a row answers it, a swipe down cancels, and a swipe up shows the next rows of a list longer than the screen;
  - Up and Down buttons, or a knob: they move the highlight, TALK answers and CANCEL cancels;
  - TALK and CANCEL alone: CANCEL moves to the next row, TALK answers, and a last row, Cancel, cancels.

  A board with only a TALK button and no touchscreen sends no `caps.choice`.

### Interpreter mode

In interpreter mode Hermes translates what is said to the device into another language instead of answering it. To the device the turn is an ordinary one: `turn.start`, `transcript` with what was said, `reply` with the translation, reply audio, `turn.end`.

The person using the device in this mode may not be its owner, so both sides keep the mode from ending unnoticed.

- `caps.interpret: 1` in `hello` means the device draws the mode and marks what it sends from it. The reference firmware announces it when it has a screen. The server sends the messages below to every device; one that does not know them ignores them and shows each translation as a reply.
- `{"type": "interpret", "on": true, "label": "ES > EN"}` (server → device) turns the mode on, or updates it. `label` is short ASCII text that names the languages: here the next recording is taken as Spanish and translated into English. The server sends the message again when the speaker switches, which is right after each `reply`.
- `{"type": "interpret", "on": false}` (server → device) turns it off.
- After every `welcome` to a paired device the server sends one of the two, so the device knows the mode from the server's word and not from its own memory. The device keeps the mode through a lost connection until then. It also leaves the mode when it is unpaired.
- A `text` or an `audio.start` sent while the device is in the mode carries `"interpret": true`. A recording keeps the mark it began with: one that is sent again after a lost connection carries it even if the mode has ended since. The server never answers a marked message. It translates it while the mode is on; otherwise it drops it and sends `interpret` with `on: false`, a `turn.end` with an empty `turn` and outcome `cancelled`, and a `notice`.
- `{"type": "interpret.flip"}` (device → server) asks the server to switch who speaks next. The server answers with a new `interpret` message, and ignores the request during a translation. The device shows the new label only when that message arrives.
- `{"type": "interpret.stop"}` (device → server) asks to leave the mode. The server stops a translation under way and answers as for a dropped message, whether or not the mode was still on. A device in the mode sends this in place of `session.new`. From firmware that does not know it, the server takes `session.new` the same way while the mode is on.
- `cancel` during a translation stops it with a `turn.end` of outcome `cancelled`. The speaker switches when the `reply` is sent: a `cancel` before it leaves the speaker as it was, and one during the speech comes after the switch.
- While the mode is on the server sends the device no `prompt` and ignores a `prompt.reply`. It sends no `choice` either, withdraws one that is on the screen when the mode starts (`choice.close`), and ignores a `choice.reply`.
- A device that draws the mode shows no `prompt` and no `choice` in it. When `interpret` turns the mode on, the reference firmware takes a question or a choice off its screen without sending an answer, and it ignores one that arrives while the mode is on. When the mode starts it also clears the last reply and transcript, so the owner's last exchange is not shown under the label or brought back with UP, and closes a card, an image, the dashboard or the profile list. A later `interpret` message with a new label leaves the translation on the screen.

The reference firmware shows `label` as the headline of the idle screen and of the reply, also while the translation is spoken: the label names who speaks next, and that person may answer before the speech ends. It draws the translation one text size larger when the whole text fits the screen that way, with the `transcript` above it at the usual size. A short CANCEL press on the idle screen sends `interpret.flip`, in place of opening the dashboard. Holding CANCEL counts down and sends `interpret.stop`.

Translations are shaped like replies. When the device's `charset` does not cover the translation's script, the server sends a line in place of the text, or a note under what is left of it; see [Interpreter mode](hermes-integration.md#interpreter-mode).

### Device actions

| Message | Direction |
|---|---|
| `{"type": "action", "id": "x1", "name": "led.set", "args": {"color": "red"}}` | server → device |
| `{"type": "action.result", "id": "x1", "ok": true, "result": {"led": "red"}}` | device → server |
| `{"type": "action.result", "id": "x1", "ok": false, "error": "color is required"}` | device → server |

Devices must answer every `action` exactly once. The server times out after about 18 s.

#### Optional `camera.capture` action

A device with a camera may advertise `camera.capture` in `hello.actions`; it takes an empty parameter object. A successful `action.result` carries:

```json
{"format":"rgb565le","width":640,"height":512,"image_b64":"<base64>"}
```

`image_b64` is Base64-encoded, tightly packed, row-major RGB565 pixels in little-endian byte order, with no row padding. For the 7B port, the maximum dimensions are 640×512 (655,360 decoded bytes; 873,816 Base64 characters). For the CoreS3 port, the maximum dimensions are 640×480 (614,400 decoded bytes; 819,200 Base64 characters). The full result stays below the gateway's current 1 MiB action-frame limit. Other camera ports must keep the serialized result within their transport's frame limit. On capture failure, the device uses the existing `action.result` error form; no new message type is introduced. The plugin saves a successful result as a PNG under `~/.hermes/gadgetpix/` and gives the agent the file's path, width, height and size, never `image_b64`.

#### The `face.set` action

A device with a display advertises `face.set` in `hello.actions`. It gives the face on the screen an expression:

| Argument | Meaning |
|---|---|
| `expression` | Required: `neutral`, `happy`, `confused`, `alert` or `sleepy`. `neutral` clears the expression |
| `seconds` | Optional, an integer from 1 to 3600: the face goes back to neutral after that long |

```json
{"type": "action", "id": "x2", "name": "face.set", "args": {"expression": "happy", "seconds": 10}}
{"type": "action.result", "id": "x2", "ok": true, "result": {"expression": "happy", "seconds": 10}}
```

- Without `seconds`, the expression lasts until the user's next turn. That is one of three things the user does on the device, in any state: starting a recording (even one that is then discarded), sending a typed message, or starting a new session. Nothing else ends it: not the reply to the turn it was set in, and not a turn Hermes starts by itself (`turn.start` with no recording or message before it, as for a device event that notifies Hermes).
- With `seconds`, the user's next turn still ends it, when that comes first.
- A new `face.set` replaces the expression and its time. A restart forgets it; a lost connection does not.
- The device draws the expression on its idle, thinking and speaking screens. On any other screen, and while the screen is off or shows the resting clock, it is kept but not drawn. The action does not wake the screen.
- An unknown `expression`, or `seconds` that is not an integer from 1 to 3600 (2.9 and `"10"` are refused, not rounded), fails with `ok: false` and changes nothing.
- The mark beside the head moves for 60 s after each `face.set`, then stands still for as long as the expression lasts.
- While an expression is set, the console's `status` carries it as `expression`.

[The mascot](architecture.md#the-mascot) says what each expression looks like.

### Telemetry and events (device → server)

| Message | Meaning |
|---|---|
| `{"type": "state", "sensors": {"battery_pct": 80, "temperature_c": 21.5}}` | Latest readings (rate limited by the device) |
| `{"type": "state", "display_sleeping": true}` | The screen went dark (`false`: it lit up); see [Screen sleep](#screen-sleep) |
| `{"type": "event", "name": "button.long_press", "data": {...}, "notify": false}` | With `notify: true`, the event is delivered to the agent as a message |
| `{"type": "event", "name": "timer.done", "data": {"label": "Pasta"}, "notify": false}` | The device's timer ran out (the label is empty when none was set). It always has `notify: false`: the alarm is the device's own, and Hermes is not interrupted. Dropped while the device is offline |

### Firmware updates

A device that advertises `caps.ota` installs a new firmware image the server streams to it. Only the server holding the device's enrolled key can authorize an image:

```
server                                   device
  | -- ota.offer -------------------------> |   size, SHA-256, version, stream
  | <------------------------- ota.ready -- |   a fresh nonce
  | -- ota.begin -------------------------> |   MAC over nonce, SHA-256 and size
  | <--------------------- ota.ack (0) ---- |
  | == binary channel 3, 4 KB frames =====> |
  | <-------- ota.ack (every 16 KB) ------- |
  | -- ota.end ---------------------------> |
  | <-------------------------- ota.done -- |   then the device restarts into the new firmware
```

| Message | Direction | Meaning |
|---|---|---|
| `{"type": "ota.offer", "stream": 12, "size": 1172496, "sha256": "<64 hex>", "version": "0.2.0"}` | server → device | An image is coming. The device answers `ota.ready`, or `ota.error` (`too_large`, `unsupported`, ...) |
| `{"type": "ota.ready", "nonce": "<base64 16 bytes>"}` | device → server | A fresh nonce for this update only |
| `{"type": "ota.begin", "mac": "<base64 HMAC>"}` | server → device | Authorizes the image (below); the device answers `ota.ack` with offset 0 |
| `{"type": "ota.ack", "offset": 16384}` | device → server | Bytes written so far: every 16 KB and at the end |
| `{"type": "ota.end"}` | server → device | All bytes sent; the device checks the size and SHA-256, then the image itself |
| `{"type": "ota.done", "version": "0.2.0"}` | device → server | Installed; the device restarts about a second later |
| `{"type": "ota.error", "code": "checksum", "message": "..."}` | device → server | The update is abandoned. Codes: `unsupported`, `bad_offer`, `too_large`, `no_offer`, `unauthorized`, `flash` (also an image whose `HGBOARD=` tag names another board), `sequence`, `size`, `checksum`, `invalid` (also an image with no board tag), `timeout`, `no_update` |
| `{"type": "ota.abort"}` | server → device | Abandon the update in progress |

```
mac = HMAC-SHA256(key, "hermes-gadget/v1|ota|" + device_id + "|" + nonce + "|" + sha256_hex + "|" + size)
```

- `sha256_hex` is the lowercase hex SHA-256 of the whole image, and `size` its length in decimal.
- The server keeps at most 64 KB unacknowledged. Frames carry consecutive sequence numbers from 0; a gap abandons the update (`sequence`).
- An update that gets no data for 30 s is abandoned (`timeout`), and so is one whose connection drops.
- The new firmware boots on probation. If it doesn't reach a server (`welcome`) within 5 minutes, or crashes first, the device goes back to the previous firmware.

#### Update images

The device receives the image file whole. The core checks only its size and SHA-256; whether it is firmware the device can run is for the port's `hg::Updater` to decide (`firmware/core/include/hg/hal.hpp`). `hermes gadget update` takes two kinds of image and refuses any other file before offering it:

- **ESP32 app images**, the build's `firmware.bin`: it starts with an `esp_image_header_t` (`0xE9`) and an `esp_app_desc_t` whose project name is `hermes_gadget` and which holds the version, and it carries an `HGBOARD=<board>` tag that names the board.
- **HGIMG1 images**, for a device that hosts the core on something other than an ESP32, such as Linux: a 108-byte header, then the payload that the device's port installs.

  | Offset | Size | Field |
  |--------|------|-------|
  | 0      | 8    | magic: `HGIMG1` and two zero bytes (`48 47 49 4D 47 31 00 00`) |
  | 8      | 32   | version: UTF-8, at most 31 bytes, zero bytes to the end of the field |
  | 40     | 64   | board: the `board` the device sends in `hello`, UTF-8, at most 63 bytes, zero bytes to the end of the field |
  | 104    | u32 LE | payload length in bytes |
  | 108    | ...  | payload |

  The plugin refuses an HGIMG1 image whose file is not exactly 108 bytes plus the payload length, whose payload is empty, or whose version or board is empty, isn't UTF-8, has no zero byte after it in its field, or is followed by anything but zero bytes. `hermes-gadget pack-update` writes one.

For both kinds, the plugin refuses an image that names another board than the device's, and one larger than `caps.ota.max_size`. The size, the SHA-256 and `max_size` count the whole file, an HGIMG1 header included, and `ota.offer` carries the image's version. The ESP32 port also refuses, while the image streams in, anything but an ESP32 app image of this firmware and an image whose `HGBOARD=` tag names another board; a port that takes HGIMG1 images reads the header the same way, refuses another board's image, and installs only the payload.

### Diagnostics

| Message | Direction |
|---|---|
| `{"type": "diag", "id": "d1"}` | server → device |
| `{"type": "diag", "id": "d1", "report": {...}, "log": "I (1234) hg: ...\n..."}` | device → server |

- `report` is the object the serial console's `diag` command prints after `@diag `: firmware, connection history, recordings and what the port adds, such as memory, reset reason and task stacks. Its fields follow the firmware and are meant for people reading a bug report, not for programs.
- `log` is the device's recent log, oldest line first, or empty when the device keeps none. A device may keep only the newest part of a long log; the reference firmware sends at most 16 KB, from the start of a line.
- The device echoes `id` when the request has one. It answers whether or not it is paired.
- The server waits about 8 s. Firmware from before this message ignores it, so no answer means the report has to come over USB.

### Saved Wi-Fi networks

A device that keeps several Wi-Fi networks says `"wifi": 1` in `hello.caps`. Hermes can list them, change their order and forget one:

| Message | Direction |
|---|---|
| `{"type": "wifi", "id": "w1"}` | server → device |
| `{"type": "wifi", "id": "w1", "ok": true, "networks": [{"ssid": "Home", "tested": true, "open": false, "state": "connected", "rssi": -52}], "max": 5, "current": "Home", "nonce": "<base64, 16 random bytes>"}` | device → server |
| `{"type": "wifi.edit", "id": "w2", "op": "move", "ssid": "Home", "to": 1, "mac": "<base64>"}` | server → device |
| `{"type": "wifi.edit", "id": "w3", "op": "forget", "ssid": "Old", "mac": "<base64>"}` | server → device |
| `{"type": "wifi", "id": "w2", "ok": true, "networks": [...], "max": 5, "current": "Home"}` or `"ok": false, "error": "..."` | device → server |

- `networks` is in the order the device tries them, and `to` is a position in it from 1. `state` is `connected`, `joining`, `in_range`, `away`, `passed_over` or `unknown`. `error` and `error_s_ago` are there when the last try to join that network failed, and `scan_s_ago`, beside `networks`, once the device has scanned.
- `mac` authorizes the edit, as in a [firmware update](#firmware-updates): HMAC-SHA256 with the device key over `hermes-gadget/v1|wifi|<device_id>|<nonce>|<op>|<to>|<ssid>`, in Base64. `to` is decimal digits, empty for `forget`. The nonce is good for one edit within 30 s, whether or not that edit is accepted.
- No message carries a password, in either direction, and none adds a network. That takes the USB console or phone setup.
- The device refuses to forget the network it is on, and every edit while it isn't paired, during a firmware update, and over the [phone relay](#relay-over-bluetooth), where the list comes without a nonce.
- An edit doesn't interrupt the connection. A new order applies the next time the device looks for a network.

### Heartbeat

- The server sends `{"type": "ping", "ts": 1727950000000}` every `heartbeat_s`, and the device answers `{"type": "pong", "ts": ...}`.
- Either side may also send `ping`.
- Either side treats 3 × `heartbeat_s` without any inbound frame as a dead connection.

## Phone app over Bluetooth

Boards whose firmware enables Bluetooth (the AMOLED-2.06, which also carries the relay; see [hardware validation](hardware-validation.md#bluetooth)) also accept a phone app over Bluetooth LE, and, on boards that turn it on, a [relay](#relay-over-bluetooth) that carries the Hermes session. The console channel is local to the device, not part of the Hermes protocol: the phone uses the [USB console](hardware.md#serial-console) syntax and can read status, change ordinary preferences and control voice turns.

| | UUID | Properties |
|---|---|---|
| Service | `dc530001-7a2a-400f-b8f6-e87185576192` | Primary, advertised |
| Command | `dc530002-7a2a-400f-b8f6-e87185576192` | Write with response; needs an encrypted, authenticated link |
| Reply | `dc530003-7a2a-400f-b8f6-e87185576192` | Notify |

- **Pairing:** the phone must pair before writing. The device accepts pairing only while **Phone app** pairing is open (device settings, or `phone pair`; two minutes). It shows a six-digit passkey, which the phone's user types: LE Secure Connections with passkey entry. The device refuses pairing outside the window, refuses Just Works pairing, and keeps up to three phones, forgetting the oldest. `phone forget` revokes command access immediately, including queued commands. The connection can stay up for one second to deliver the reply. Disconnecting or forgetting the phone cancels a recording it started if capture is still in progress. Audio already transmitted cannot be recalled. A factory reset can unpair phones before a local credential erase fails. An incomplete erase returns an error even if the bonds were removed. After a local erase error, restart and repeat the original command over USB before pairing again. A retry on the same boot cannot confirm what remains in flash. Both `phone forget` and `factory-reset` wait for the Bluetooth host to confirm that it removed the bonds. If removal is unconfirmed, assume the phone may still be paired after restart. If a passkey was pending, wait for disconnect and retry over USB. After a storage error or timeout, restart and repeat the original command over USB. For a factory reset, run `factory-reset` again after restarting. Only if it fails to confirm bond removal can you use `factory-reset local` over USB on that same boot to erase local credentials and settings. This works even if Bluetooth started but later failed. This cannot confirm bond removal. Do not transfer the watch until a full reset succeeds.
- **Recording ownership:** During a watch recording or a pending audio upload, Bluetooth console commands are read-only. The phone that started a capture can finish it, cancel it or forget the bond before release. Bluetooth `cancel` only stops an active capture started by that phone. After submission, use the watch or USB to cancel the Hermes turn. Use USB for immediate bond removal during an upload.
- **Text during recording:** The console returns `@error recording in progress` for `say` during capture or while buffered audio is waiting to finish uploading. Retry after the recording finishes.
- **Questions and approvals:** Answer on the watch or over USB. Pairing a phone does not authorize `yes`, `no`, `choose` or button responses to questions. While a question is pending, the Bluetooth console can read status, help, diagnostics and settings, forget phones or finish an existing phone recording.
- **Local controls:** Use USB or the watch to choose Wi-Fi networks and open setup. Bluetooth cannot navigate settings, start pairing, change network or gateway credentials, run `forget-key` or perform either form of `factory-reset`. A phone can still revoke phone access with `phone forget`.
- **Updates:** On a new image awaiting confirmation, Bluetooth stays off and factory reset is unavailable on Bluetooth boards. The watch uses direct Wi-Fi to confirm the image even with `link phone` saved. The saved mode takes effect again once the relay is ready. This keeps new bond decisions out of firmware that may automatically roll back to a version that ignores them.
- **Interrupted removal:** Once the watch records a forget request, all phone access stays blocked across restarts until the bond store is verified empty. If power fails before that record is saved, repeat the command over USB.
- **Interrupted pairing:** If the watch loses power or disconnects before it can confirm the pairing outcome, it blocks all phones, including previously paired phones. Restart after a storage error. Run `phone forget` over USB to clear all bonds, then pair again.
- **Advertising:** the device advertises its name and the service while pairing is open, about once a second while a phone is paired, and not at all otherwise. One phone connects at a time.
- **Commands:** subscribe to Reply, then write one console line (UTF-8, up to 256 bytes) to Command. Wait for its reply before writing the next; a third pending line is refused with "insufficient resources".
- **Replies:** the reply text arrives in notifications sized to the link's MTU, ending with a single `0x00` byte. `@error device busy` means the device didn't answer within 3 s.
- **State:** `status` includes `"phone": {"paired": 1, "connected": true, "pairing": false}` on these boards; `phone` alone returns the same object as `@phone {...}`.

### Relay over Bluetooth

When Wi-Fi can't reach Hermes, the phone app opens the WebSocket for the device and passes its frames over a Bluetooth channel. Hermes sees an ordinary device connection: the protocol and the plugin are unchanged.

**Before using the relay.** Enroll over Wi-Fi first. A relayed session can answer a challenge for an enrolled device, but cannot enroll the device key. Access tokens, firmware updates and image confirmation require a direct connection. The relay omits `caps.ota` and rejects update offers with `ota.error` code `unsupported`. Before an update, run `status` and confirm that `phase` is `online` and `relay.active` is `false`. If `auto` stays on the phone after a failed recovery, or the mode is `phone`, run `set link wifi` and wait for that direct session before starting the update. Only bond a phone you trust. It can use the device console, sees the server URL and session contents, and can alter relayed messages.

**Relay characteristic.** `dc530004-7a2a-400f-b8f6-e87185576192` in the same service. Properties: read (needs an encrypted, authenticated link) and notify. A phone still has to be bonded to read the value or open the channel. The value is 3 bytes: the channel's PSM as a little-endian `u16`, then a `u8` "relay wanted" flag (1 or 0). The device notifies when the flag changes: it sets it when it wants a session and the channel isn't open, and clears it once the channel opens or the device gives up. A phone that sees 1 opens the channel.

**Channel.** An L2CAP connection-oriented channel on PSM `0x0081`; the device offers an SDU of 4096. The device accepts it only from a bonded, authenticated phone, and one channel at a time. The channel is a byte stream of relay frames that doesn't depend on SDU boundaries: `[u8 type][u24 length, big-endian][payload]`, with a payload of at most 65536 bytes. An unknown type or a longer payload breaks the stream.

| Type | Name | Direction | Payload |
|---|---|---|---|
| `0x01` | `open` | device → phone | JSON `{"url": ..., "subprotocol": ...}`: the device's `server` setting (the firmware's built-in default when that is empty) and the Hermes subprotocol |
| `0x02` | `opened` | phone → device | empty: the WebSocket is open |
| `0x03` | `closed` | both | JSON `{"reason": ..., "detail": ...}` |
| `0x04` | `text` | both | one WebSocket text message |
| `0x05` | `binary` | both | one WebSocket binary message |
| `0x06` | `mic-opus` | device → phone | the 4-byte binary header, then one Opus packet |
| `0x07` | `ping` | both | 4 bytes, a little-endian counter |
| `0x08` | `pong` | both | the ping's 4 bytes, echoed |

**Session.** Each session uses a fresh channel. After `closed`, discard pending frames and open another channel only when the device requests it. The device sends `open`. The phone checks that `url` equals the device's `server` setting, or the firmware's built-in default when that setting is empty, opens the WebSocket with that subprotocol and answers `opened`. Until `opened`, the device passes no `text` or `binary` frames to its client. Then frames pass through in both directions. Either side sends `closed` to end the session, and a dropped channel ends it with the reason `peer`. The device's own reasons are `peer` (also for a close the device asks for), `decode` (a bad frame, or `open` or `mic-opus` from the phone) and `timeout`. A reason the phone sends is passed on as it is.

**mic-opus.** The device keeps the binary header and replaces the microphone samples with one Opus packet: mono, VoIP, 24 kbps. A 40 ms frame (640 samples at the default 16 kHz) is packed this way; 10, 20 and 60 ms frames would be too, and any other size, an odd byte count, a non-audio channel, an encoder that failed to start for the session or a failed encode goes out as plain `binary`. The phone decodes the packet to PCM16 little-endian and sends the header plus the samples to Hermes as one WebSocket binary message.

**Pings.** Each side sends `ping` every 10 s and answers the other's with `pong`. When the fourth ping falls due with three still unanswered, about 40 s after the last `pong`, the device ends the session with `closed` and the reason `timeout`.

**Choosing the link.** Use USB to set `link` to `auto` (the default), `wifi` or `phone`. The Bluetooth console can read this preference but cannot change it. A configured or built-in access token or an unconfirmed update forces direct Wi-Fi even when `phone` is saved. The saved preference applies again once the relay is allowed and ready. With `auto` the device keeps Wi-Fi until it has been down, or its connection attempts have failed, for 10 s and a bonded phone is connected; then it connects through the phone. It tries Wi-Fi after 10 s of successful TCP probes. If the WebSocket upgrade or Hermes handshake fails and the watch falls back to the phone, it ignores further TCP successes until Wi-Fi disconnects or the watch accepts a direct Hermes `welcome`. Select `wifi` to retry manually. If the relay server cannot start, the watch uses Wi-Fi regardless of the saved mode. It keeps the same link during a recording, a turn, playback or a firmware update. A busy pause restarts the recovery interval. Once the switch is approved, stopping the probe leaves Wi-Fi selected for the reconnect. A manual `reconnect` does not count as a link failure. `status` includes the `relay` object on these boards:

```json
"relay": {"link": "auto", "active": false, "since_ms": 0, "last_error": "", "encode_max_us": 0}
```

`link` shows the effective mode, including `wifi` when a direct session is required or the relay is unavailable. `get link` shows the stored setting. `active` is true while the phone carries an open session, and `since_ms` is how long. `last_error` is the last session's close, as `reason: detail`. `encode_max_us` is the longest Opus encode so far, in microseconds.

**Golden vectors.** [`relay-vectors.json`](relay-vectors.json) has one frame for each type, in hex. `firmware/tests/test_relay.cpp` checks the firmware's encoder and decoder against them; a phone app can use the same file.

**Service Changed.** After a phone's link is encrypted with its bonded keys, the device sends a Service Changed indication for the whole attribute range. A phone bonded before the relay characteristic existed has cached the old service table and would never see it otherwise.

## Versioning

- `proto` is a single integer, and a server rejects versions it does not speak.
- Adding optional fields or new message types does not change the version. Receivers ignore unknown types and fields.
- Changing the meaning of an existing field does.
