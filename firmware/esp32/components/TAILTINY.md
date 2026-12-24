# TailTiny (vendored)

`tailtiny/` and `wireguard_lwip/` are [TailTiny](https://github.com/Asimmimx/tailtiny) 3.2.0 at commit `f80f07798287ebdbc8681177bfc2a106d048ea70`: `components/tailtiny/` there, with its `LICENSE` and `x25519-license.txt` from the repository root, and the `wireguard_lwip` it nests in `components/` moved up beside it so ESP-IDF finds both. This repository stores the files with LF line endings; upstream's are CRLF. Licenses: [TailTiny-MIT](../../../LICENSES/TailTiny-MIT.txt), [wireguard-lwip-BSD-3-Clause](../../../LICENSES/wireguard-lwip-BSD-3-Clause.txt), [STROBE-x25519-MIT](../../../LICENSES/STROBE-x25519-MIT.txt).

Each change below has its own patch in `tailtiny-patches/`, applied in order with `patch -p1 -d firmware/esp32/components`. To compare with upstream, `diff -r --strip-trailing-cr` a fresh copy, laid out as above, against these directories.

To update: copy the new upstream release the same way, then reapply the patches in order and resolve what no longer applies.

## From upstream since 3.1.0

This firmware used to patch these in; they are in TailTiny since 3.1.0, contributed from here ([#2](https://github.com/Asimmimx/tailtiny/pull/2), [#4](https://github.com/Asimmimx/tailtiny/pull/4), [#6](https://github.com/Asimmimx/tailtiny/pull/6) to [#12](https://github.com/Asimmimx/tailtiny/pull/12)):

- **ESP-IDF 6:** cJSON from the component registry, the UART and GPIO driver components, GCC 15's `nonstring` constants, Mbed TLS 4's PSA randomness for the relay's TLS, and the Noise channel's ChaCha20-Poly1305 from wireguard-lwip (`src/ml_noise_aead.h`). `firmware/tests/test_tailtiny_aead.cpp` still checks that wrapper against RFC 8439.
- **The relay's certificate is verified** (`CONFIG_ML_DERP_VERIFY_CERT`, on by default): against the firmware's CA bundle and the relay's host name. `tests/test_firmware_source.py` checks that the vendored code requires it and that no board turns it off.
- **One lock for WireGuard's state** (`wireguard-platform.h`, `src/wireguardif.c`): the timers and incoming packets on TailTiny's WireGuard task and the outgoing packets on lwIP's thread no longer share keypairs and counters without a lock. `tests/test_firmware_source.py` checks the rule.
- **Light sleep while the tailnet is idle:** the DERP and WireGuard tasks wait for work instead of polling. TailTiny registers ESP-IDF's eventfd VFS in `tailtiny_init()`; this firmware doesn't register it itself.

## New in 3.2.0

- **`CONFIG_ML_TASK_DERP_CORE`** ([#16](https://github.com/Asimmimx/tailtiny/pull/16)) picks the core for the DERP relay task. The relay's TLS handshake takes about 3 s of CPU on an ESP32-S3 at priority 5, and on core 0 it held up this firmware's UI loop (`app_main`, core 0, priority 1): the screen froze for 2.6 to 2.9 s while the tailnet connected. The [tailnet build settings](../../../docs/hardware-validation.md#tailnet) set it to 1. Single-core chips ignore it.
- **The rest of the idle work** ([#13](https://github.com/Asimmimx/tailtiny/pull/13), [#15](https://github.com/Asimmimx/tailtiny/pull/15)): the coord and net_io tasks wait for work too, so no TailTiny task wakes every 100 ms.
- **A handshake after a reboot is answered** ([#14](https://github.com/Asimmimx/tailtiny/pull/14)): the WireGuard handshake timestamp is the wall clock (or the control server's time until the clock is set), so the Hermes host no longer drops a rebooted gadget's initiations as replays.
- **A control update that changes nothing doesn't reset peers** ([#17](https://github.com/Asimmimx/tailtiny/pull/17)) or rewrite the NVS peer cache; that stalled the first second after connecting.
- **From the maintainer:** WireGuard goes over DERP until DISCO confirms a direct path (peers behind carrier-grade NAT no longer get a one-way tunnel), peers the control server removes are removed, unanswered handshakes stop after 90 s, a silent session is re-handshaken after 15 s, the replay window is checked before the endpoint moves, a dead relay connection is noticed after 150 s, and `tailtiny_stop()` waits for its tasks. See TailTiny's [changelog](https://github.com/Asimmimx/tailtiny/blob/v3.2.0/CHANGELOG.md#v320-2026-11-11).

## Changes

1. **Build** (`01-build.patch`). For this firmware:
   - Both `CMakeLists.txt` compile their sources only with `CONFIG_HG_TAILNET` (`main/Kconfig.projbuild`); their requirements stay unconditional, because ESP-IDF resolves requirements before the sdkconfig exists. TailTiny's Kconfig menu depends on `HG_TAILNET`.
   - `idf_component.yml` drops the nested `wireguard_lwip` path: it sits beside TailTiny here.
2. **Why registration failed is kept** (`02-registration-error.patch`). `src/ml_coord.c` and `include/tailtiny_internal.h`: a new `last_error` field holds why registration last failed (the auth key was rejected, the device waits for approval, or the control server's own reason), and is cleared on connect, so the device screen can say what's wrong. Upstream only logs it.
3. **Smaller task stacks, one quieter log line** (`03-stacks-and-log.patch`). `include/tailtiny_internal.h`: the four task stacks go from 8/14/12/8 KB (net_io, derp_tx, coord, wg_mgr) to 5/8/9/5 KB: the peaks measured with `diag` on an AMOLED-1.75C after a voice reply (2.9, 4.4, 6.4 and 2.5 KB), plus 2 to 3.6 KB each. They live in internal RAM, which the audio path needs. `src/ml_wg_mgr.c`: the "WG peer UP" line in `ml_wg_mgr_peer_is_up()` logs at debug, not info, because the gadget polls it every second.
4. **A factory reset says whether it worked** (`04-factory-reset-result.patch`). `src/tailtiny.c`: `tailtiny_factory_reset()` returned `ESP_OK` even when erasing the keys or the cached peers failed. It now returns the error, so the port keeps its request to erase and tries again at the next boot.
5. **An expired key doesn't count as a live session** (`05-expired-keys-not-up.patch`). `src/wireguardif.c`: `wireguardif_peer_is_up()` counted the peer as up while either its current or its previous keypair was marked valid. The timers wipe an expired current key, but nothing ages out the previous one, so a session that had died long ago still read as up, and the port never showed the Hermes host as unreachable or started the reconnect grace. A key now counts only while it is younger than `REJECT_AFTER_TIME` (180 s), the age after which WireGuard won't use it.
6. **WireGuard's device isn't kept in `netif->state`** (`06-netif-state.patch`). `src/wireguardif.c`, `src/wireguardif.h`, `src/ml_wg_mgr.c` and `src/ml_zerocopy.c`: ESP-IDF 6.1's lwIP status callback takes `netif->state` for its own `esp_netif_t` and dereferences it whenever an interface or its link goes up or down, so a tailnet build could panic as soon as WireGuard came up. The device now has its own pointer, read with `wireguardif_device()`, and `netif->state` stays NULL. `tests/test_firmware_source.py` checks that nothing reads the device from there again.
