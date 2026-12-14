<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Release Builds

A plain `west build` makes a **dev build**. Dev builds are easy to work with:
any host can rewrite the config with no handshake, the watchdog is off so a
debugger can halt the core, and the image is signed with a public development
key. A device you ship must not work that way.

The `remappr-release` snippet turns a dev build into a **release build**. It is
the only switch; dev defaults never change.

## What changes

| | Dev build | Release build |
| --- | --- | --- |
| Control auth | Off | On (keyboard, mouse, joystick) |
| Watchdog | Off | On |
| Shell | Only if a bench fragment adds it | Forced off |
| Debug logs | Per module | Compiled out (info, warning, error stay) |
| BLE pairing | LE Secure Connections | LE Secure Connections, legacy pairing refused |
| Signing key | Development key | **Your own key** |

## 1. Make a signing key

Once per product line. Keep it **outside** the repository and back it up: a
device whose bootloader carries your public key boots only images signed with
your private key.

```sh
python3 bootloader/mcuboot/scripts/imgtool.py keygen -t ecdsa-p256 -k ~/keys/remappr-u5.pem
```

The key type must match the board's MCUboot signature type:

| Board | MCUboot | `imgtool keygen -t` |
| --- | --- | --- |
| `nucleo_u5a5zj_q`, `nucleo_u575zi_q`, `nrf54lm20dk/nrf54lm20a/cpuapp` | yes | `ecdsa-p256` |
| `nrf52840dk/nrf52840`, `nrf52840dongle/nrf52840`, `promicro_nrf52840/nrf52840/uf2` | no | none (image not signed) |

To check another board, build it once and look for
`SB_CONFIG_BOOT_SIGNATURE_TYPE_*` in `<build>/zephyr/.config`.

## 2. Build

### Manually

Add `-S remappr-release` (after any other snippet) and the key's absolute path.
The `\"` quoting is needed because the value is a Kconfig string:

```sh
west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/release remappr-firmware/app/remappr \
	-S remappr-release -- \
	-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_u5a5 \
	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q \
	-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$HOME/keys/remappr-u5.pem\"
```

With feature snippets: `-S remappr-ble -S remappr-release`.

To avoid typing the key path, put it in a sysbuild fragment outside the repo:

```kconfig
# ~/keys/release.conf
SB_CONFIG_BOOT_SIGNATURE_KEY_FILE="/home/me/keys/remappr-u5.pem"
```

and pass `-DSB_EXTRA_CONF_FILE=$HOME/keys/release.conf` instead.

### From JSON

Add the snippet (last) and the key to the device's `build.json`:

```json
"snippets": ["remappr-release"],
"sysbuild": {"BOOT_SIGNATURE_KEY_FILE": "/home/me/keys/remappr-u5.pem"}
```

then build as usual with `build_from_json.py <recipe> --run`
([[Building With JSON|Building-With-JSON]]).

## What the build refuses

The release profile adds checks at configure time. The build **stops** when:

- the signing key is empty or missing, is one of MCUboot's published keys, or
  sits inside the repository (or an unsigned image is requested);
- the watchdog is off. On a new board, enable the node behind the `watchdog0`
  alias in the board's overlay or shield (for example `&iwdg { status = "okay"; };`
  on STM32);
- a shell is on;
- BLE legacy pairing is allowed;
- control auth is off in an image that wires it (keyboard, mouse, joystick).

It **warns** when the board has no MCUboot (unsigned image) and when an image
has a control plane without auth (today, the dongle).

## After flashing

- Flash MCUboot **and** the app the first time: the bootloader carries your
  public key. Dev-signed images no longer boot on it, and release images do not
  boot on a dev-key bootloader.
- Use `--seal` with `control_cli` for any change (`push`, settings):
  `python3 control_cli.py --seal push cfg.rmbc`
  ([[Flashing and Configuration|Flashing-and-Configuration]]).
- The mouse and the joystick have no presence button, so they bond the first
  host only; a different host needs the stored bonds cleared first.

## Not covered yet

- Control auth on the dongle.
- Locking the debug port (STM32 RDP, nRF APPROTECT): a one-way provisioning
  step, not a build setting.
- MCUboot downgrade prevention and BLE privacy (resolvable private addresses).

The full reference is
[`docs/dev/release-builds.md`](https://github.com/Wolffyx/Ramappr-firmware/blob/main/docs/dev/release-builds.md).
