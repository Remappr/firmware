<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Remappr Firmware

Remappr is one modular firmware platform for many kinds of input devices:
keyboards and keyboard nodes, mice, 2.4 GHz dongles, radio coprocessors and the
split or clustered devices built from them. It is built on Zephyr (through the
Nordic nRF Connect SDK), so it is not tied to one chip or one board: a device is
any board Zephyr supports that has the peripherals its role needs, described in
devicetree. The microcontrollers it has been tested on are listed
[below](#tested-microcontrollers).

Three rules shape the whole tree:

- **One platform, many devices.** Every device type is assembled from the same
  modules. A new device type adds an app or a board, not a fork of the core.
- **Hardware is described, not coded.** Pins, matrices, LEDs and radios come
  from devicetree (a board or shield), never from constants in C.
- **Behavior is configured, not compiled.** What a device does — keymap,
  behaviors, combos, macros, lighting, its role in a cluster, link timing — comes
  from a JSON configuration that the Remappr app compiles into a binary blob
  (`RMBC`) and pushes to the device. The firmware never parses JSON; it validates
  and decodes the blob, and a blob it cannot honor is refused.

The long-form vision is in the
[architecture plan](docs/plans/remappr_firmware_architecture_plan.md) (§0–§1) and the
[universal modular architecture plan](docs/plans/universal_modular_firmware_architecture_plan.md).

## Device types

One image per device type. Each needs only the peripherals listed; the board
and shield devicetree supply them.

| Device type | Image | Needs | Runtime JSON config | Status |
| --- | --- | --- | --- | --- |
| Keyboard node — standalone, or the coordinator / follower of a cluster | [`app/remappr`, preset `keyboard`](app/remappr/src/node/keyboard/README.md) | Key inputs (matrix, direct pins, encoders); a USB device controller; optionally a 2.4 GHz radio (on-chip or a coprocessor over SPI), BLE, UARTs for the node bus, LEDs | Yes: the full blob | Proven on hardware |
| Mouse | [`app/remappr`, preset `mouse`](app/remappr/src/node/mouse/README.md) | A pointer sensor or input device; USB; optionally a 2.4 GHz radio | Yes: DPI, acceleration curve, inverts, scroll, button map, radio settings | Proven on hardware, with the PAW3395 sensor (our own driver) |
| Joystick — gamepad or flight stick | [`app/remappr`, preset `joystick`](app/remappr/src/node/joystick/README.md) | Analog axes (ADC), buttons, optionally a d-pad; USB; optionally a 2.4 GHz radio | Yes: per-axis mapping, invert, curve and deadzones, hat ways, button actions; calibration stays on the unit | Builds; not yet on hardware |
| 2.4 GHz USB dongle | [`app/remappr`, preset `dongle`](app/remappr/src/dongle/README.md) | A 2.4 GHz radio and a USB device controller | Yes: its own settings (pairing window, failsafe, NKRO, …) | Proven on hardware |
| Radio coprocessor — the radio half of a split device | [`app/remappr`, preset `coproc`](app/remappr/src/coproc/README.md) | A 2.4 GHz radio and an SPI slave | Its radio settings, from the main MCU's config | Proven on hardware |
| Cluster simulator — a test harness, not a product | [`app/remappr`, preset `sim`](app/remappr/src/sim/README.md) | — | — | `native_sim` |

Known gaps against the vision (tracked in [docs/README.md](docs/README.md#known-gaps)):

- Some identity values are still build-time settings: the node-bus node ID,
  USB VID/PID and strings, and the BLE name. The 2.4 GHz TDMA timing stays
  build-time on purpose: the dongle and every node must agree on it.

## Tested microcontrollers

The firmware is written against Zephyr APIs and devicetree, not against these
parts; this is where it has actually run. "Build only" means the image builds in
CI but has not been run on that part.

| Microcontroller | Roles tested | Status |
| --- | --- | --- |
| STM32U5A5 | Keyboard node; split-device main MCU (radio on a coprocessor); cluster coordinator | Proven on hardware |
| STM32U575 | Keyboard node; cluster follower | Proven on hardware |
| nRF52840 | Keyboard node with on-chip 2.4 GHz and BLE; mouse; 2.4 GHz dongle; radio coprocessor | Proven on hardware |
| nRF54LM20A | Keyboard node | Build only |
| nRF54L15 | Radio coprocessor | Build only |

The 2.4 GHz radio currently has a Nordic (ESB) backend; other radio families
plug in behind the same interface
([adding a wireless family](docs/dev/adding-a-wireless-family.md),
[adding a radio backend](docs/dev/adding-a-radio-backend.md)).

## How configuration flows

```text
JSON config ──(Remappr app: schema + compiler)──► RMBC blob ──(USB / BLE / dongle relay)──► device
                                                                                             │
board / shield devicetree ──(west build)──► firmware image ─────────────────────────────────┘
```

- **JSON schema and compiler** live in
  [`remapprClientFirmware`](https://github.com/Wolffyx/remapprClientFirmware)
  (`src/config/`): the Zod schema the app validates against, the `remappr`
  JSON→RMBC compiler, and the `remappr-board` compiler that turns a JSON board
  description into a devicetree shield for this repo.
- **The app** is [`remappr`](https://github.com/Wolffyx/remappr).
  It edits the JSON, compiles it and pushes the blob.
- **The blob format** is defined in
  [`lib/config_blob/include/remappr/config_blob.h`](lib/config_blob/include/remappr/config_blob.h): a header and
  a list of tables (layers, bindings, behaviors, combos, macros, RGB, mouse,
  encoders, cluster map, link profile, autocorrect, …). Readers skip unknown
  tables, so newer configs load on older firmware where they can.
- **The control protocol** that carries the blob (and diagnostics) is the
  [universal request/response protocol](docs/protocols/universal-request-response-protocol.md).

The config schema and the compiler live only in the package above. The
firmware's golden test decodes a blob that compiler wrote
(`tests/config_blob/golden/`).

## Repository layout

| Path | What it is |
| --- | --- |
| [`lib/`](lib) | Pure C logic: no Zephyr calls, unit-tested on `native_sim` (behavior engine, config blob, radio protocol and link core, node protocol, crypto, …) |
| [`subsys/remappr/`](subsys/remappr) | The only code that touches Zephyr: USB/BLE HID, host-link arbiter, node bus, radio link, control plane, config store, UI, OTA |
| [`app/`](app) | One thin image per device type ([table above](#device-types)) |
| [`include/remappr/`](include/remappr) | Public headers shared by several modules; every other public header sits in its module's `include/remappr/`, and all are included as `<remappr/x.h>` |
| `modules/remappr-boards` (west project `remappr_boards`) | The boards catalog: controllers, their memory maps, and the board-gen shields (keys, LEDs and other parts of a device, in devicetree) the build matrix uses |
| [`snippets/`](snippets) | Build add-ons: radio over SPI, BLE, node-bus roles, failover, the release profile |
| [`drivers/`](drivers), [`dts/`](dts) | Out-of-tree drivers and devicetree bindings (e.g. `remappr,kbd-matrix`) |
| [`tests/`](tests) | One `native_sim` twister suite per module |
| [`tools/`](tools) | Host tools: `control_cli` (talk to a device), dev scripts, the legacy compiler |
| [`docs/`](docs) | Specs, plans, standards, bench logs — start at [docs/README.md](docs/README.md) |

The three code tiers (`lib/` → `subsys/` → `app/`) and their rules are in
[CONTRIBUTING.md](CONTRIBUTING.md).

## Building and testing

This repo is the west manifest of a T2 workspace (it pins NCS 3.3.0):

```sh
west init -l remappr-firmware && west update
```

Build an image for a board. The shield describes the device's keys and LEDs;
snippets add transports and roles (for example `remappr-radio-spi`,
`remappr-ble`, `remappr-node-bus-main`):

```sh
west build -p always -b <board> remappr-firmware/app/<image> \
	[-S <snippet> ...] -- -D<image>_SHIELD=<shield>
```

Each `app/*/README.md` has a concrete example.

For a device you ship, add `-S remappr-release` and your own MCUboot signing
key. That turns on control auth and the watchdog and turns off the dev
conveniences. See [docs/dev/release-builds.md](docs/dev/release-builds.md).

Run the unit tests on `native_sim` (about 90 s, about 60 % of the CPU):

```sh
remappr-firmware/tools/dev/twister.sh
```

Workspace setup details, CLion presets and the PR gate are in
[CONTRIBUTING.md](CONTRIBUTING.md). Talk to a running device with
[`tools/control_cli`](tools/control_cli/README.md).

## License

`GPL-3.0-or-later WITH GPL-3.0-linking-exception` — see [LICENSE](LICENSE),
[LICENSE-EXCEPTION](LICENSE-EXCEPTION), and [NOTICE](NOTICE).
