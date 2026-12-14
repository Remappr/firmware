<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Release builds

A plain `west build` makes a **dev build**. Dev builds are easy to work with:
any host can rewrite the config with no handshake, the watchdog is off so a
debugger can halt the core, and a HIL fragment can add a shell. A device you
ship must not work that way.

The `remappr-release` snippet turns a dev build into a **release build**. Dev
defaults do not change. The snippet is the only switch.

## How to build one

1. Make a signing key once. Keep it outside this repository and back it up.
   The key type must match the board's MCUboot signature type (table below):

   ```sh
   python3 bootloader/mcuboot/scripts/imgtool.py keygen -t ecdsa-p256 \
   	-k ~/keys/remappr-u5.pem
   ```

2. Build with the snippet and pass the key's absolute path. The `\"` quoting is
   needed because the value is a Kconfig string:

   ```sh
   west build -p always -b nucleo_u5a5zj_q remappr-firmware/app/remappr \
   	-S remappr-release -- -DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_u5a5 \
   	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q \
   	-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$HOME/keys/remappr-u5.pem\"
   ```

   To avoid typing the key path each time, put the line
   `SB_CONFIG_BOOT_SIGNATURE_KEY_FILE="/abs/path/key.pem"` in a sysbuild conf
   file outside the repo and pass `-DSB_EXTRA_CONF_FILE=/abs/path/release.conf`.

3. Combine it with feature snippets as usual. Put `remappr-release` last so its
   settings win: `-S remappr-ble -S remappr-release`.

MCUboot builds its public key from the same file, so a device flashed with
this bootloader boots only images you signed. Dev-key images no longer boot on
it, and release images do not boot on a dev-key bootloader.

| Board | MCUboot | Signature type | `imgtool keygen -t` |
| --- | --- | --- | --- |
| `nucleo_u5a5zj_q`, `nucleo_u575zi_q`, `nrf54lm20dk/nrf54lm20a/cpuapp` | yes | ECDSA P-256 | `ecdsa-p256` |
| `nrf52840dk/nrf52840`, `nrf52840dongle/nrf52840`, `promicro_nrf52840/nrf52840/uf2` | no | none (image not signed) | none |

The signature type and the dev key come from the preset's image class
(`app/remappr/Kconfig.sysbuild`, one key per class in `keys/dev/`, which a
release build refuses). To check it, look
for `SB_CONFIG_BOOT_SIGNATURE_TYPE_*` in `<build>/zephyr/.config`.

## What the snippet changes

| Setting | Dev build | Release build |
| --- | --- | --- |
| Control auth (§19): `CONFIG_REMAPPR_CONTROL_AUTH`, `_SVC` | off (no default) | on in every image with the shared device runtime (keyboard_node, mouse, joystick) wherever it has the control protocol: `subsys/remappr/device_runtime/Kconfig` defaults both to y from `CONFIG_REMAPPR_RELEASE`. The dongle has no auth yet. |
| BLE pairing | `BT_SMP_SC_PAIR_ONLY=y` is Zephyr's default | must stay on: a fragment that turns legacy pairing back on stops the build |
| `CONFIG_REMAPPR_WATCHDOG` | off | on. The board's own devicetree config enables the node behind `watchdog0` (the bench boards' keyboard overlays enable `&iwdg` on the STM32 Nucleo boards and `&wdt31` on the nRF54LM20 DK); the snippet names no board. |
| Shell (`CONFIG_SHELL`) | off unless a HIL fragment adds it | forced off. A fragment or a `select` that turns it back on stops the build. |
| Log mode | deferred. Immediate on the dongle DK and the sim preset. | deferred on the nRF52840 DK (the dongle). The sim preset is not covered. |
| Debug logs | per module | compiled out (`CONFIG_LOG_MAX_LEVEL=3`). Info, warning and error logs stay. |

LE Secure Connections pairing is required, not *Secure Connections Only* mode
(`BT_SMP_SC_ONLY`). That mode asks for authenticated (MITM) pairing, and the
firmware has no passkey or numeric-comparison input. The connection still asks
for an encrypted link (security level 2), as dev builds do.

## What the build checks

`CONFIG_REMAPPR_RELEASE=y` adds no code. It adds configure-time checks
(`subsys/remappr/release/CMakeLists.txt`). They are CMake errors, not Kconfig
dependencies: Kconfig only warns when an assigned value does not take, so a
dependency would let one fragment turn the whole profile off and the build
would still pass.

- **No legacy pairing.** The build stops if `CONFIG_BT_SMP` is on and
  `CONFIG_BT_SMP_SC_PAIR_ONLY` is off.
- **Watchdog on.** The build stops if `CONFIG_REMAPPR_WATCHDOG` is off. It
  resolves to n on its own when the board's `watchdog0` node is disabled, so a
  new board enables that node in its own overlay (board-gen output or a bench
  `boards/<board>_<preset>.overlay`).
- **No shell.** The build stops if `CONFIG_SHELL` is on.
- **Control auth on where the image wires it.** The shared device runtime
  (`CONFIG_REMAPPR_DEVICE_RUNTIME`: keyboard_node, mouse, joystick) wires auth
  into the control transports and turns on `CONFIG_REMAPPR_CONTROL_AUTH_WIRED`.
  If the image has the control protocol, the build stops when
  `CONFIG_REMAPPR_CONTROL_AUTH` or `_SVC` is off. `_SVC` needs
  `CONFIG_SETTINGS`. The mouse and the joystick have no presence button, so
  they bond the first host only; a different host needs the stored bonds
  cleared first.
- **The signing key must be yours.** The build stops if the key is empty or
  missing, if it is one of MCUboot's published `root-*.pem` / `enc-*.pem` files,
  or if it is inside this repository. It also stops if
  `CONFIG_MCUBOOT_GENERATE_UNSIGNED_IMAGE=y`. The same rules apply to an
  encryption key if one is set.
- **No MCUboot on this board:** a warning that the image is unsigned.
- **A control plane in an app with no auth:** a warning. Today that is the
  dongle. It takes config over USB but has no auth yet.

## Compile checks without a real key

The twister scenarios (`app/*/sample.yaml`, the `*.release` ones) have no real
key. On MCUboot boards they set `CONFIG_REMAPPR_RELEASE_ALLOW_DEV_KEY=y`. That
option turns the dev-key error into a warning, and it exists only for these
compile checks. Never ship an image built with it: anyone can sign images for
that bootloader.

```sh
twister -T remappr-firmware/app --all --build-only --disable-warnings-as-errors \
	-s app.remappr.keyboard.nucleo_u5a5.release
```

## Negative checks

`tests/release_profile/check_guards.sh` configures (`--cmake-only`) one release
build per rule, each with that rule broken, and passes only if each stops with
its own message. It first configures an unbroken release build, so a case
cannot pass by failing for some other reason.

```sh
tests/release_profile/check_guards.sh            # build dirs in <west topdir>/build_release_guards
```

In a git worktree, pass the module list too:
`RELEASE_GUARDS_CMAKE_ARGS="-DZEPHYR_MODULES=..."`.

Setting `CONFIG_REMAPPR_RELEASE=n` after the snippet turns every check off.
That is an explicit opt-out, not something the build can catch.

## Not covered yet

- Control auth on the dongle: it needs control-path code first.
- A way to bond a second host to a mouse or a joystick (they have no presence
  button to open the bind window).
- Locking the debug port (STM32 RDP, nRF APPROTECT). This is a one-way
  provisioning step, not a build setting.
- MCUboot hardening, such as downgrade prevention, and BLE privacy (resolvable
  private addresses).
