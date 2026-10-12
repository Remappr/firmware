<!-- SPDX-License-Identifier: Apache-2.0 -->
# Remappr Firmware

Remappr is one modular firmware platform for many kinds of input devices:
keyboards and keyboard nodes, mice, 2.4 GHz dongles, radio coprocessors and the
split or clustered devices built from them. It is built on Zephyr (Nordic nRF
Connect SDK 3.3). It runs on nRF52840 and STM32U5 boards today; nRF54 targets
build in CI but have not been run on hardware.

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
[architecture plan](docs/remappr_firmware_architecture_plan.md) (§0–§1) and the
[universal modular architecture plan](docs/universal_modular_firmware_architecture_plan.md).

## Where things stand

The platform is real but the vision is not complete everywhere. What is true
today:

| Device type | App | Runtime JSON config | Hardware status |
| --- | --- | --- | --- |
| Keyboard node (also the cluster coordinator and follower) | [`app/keyboard_node`](app/keyboard_node) | Yes: the full blob | Proven on STM32U5A5 / U575 Nucleo boards and the nRF52840 DK |
| Mouse | [`app/mouse`](app/mouse) | No | Builds; not yet proven on hardware |
| 2.4 GHz USB dongle | [`app/dongle`](app/dongle) | No | Proven (nRF52840 dongle and DK) |
| Radio coprocessor (the radio half of a split device) | [`app/radio_coprocessor`](app/radio_coprocessor) | No (follows its main MCU) | Proven (nRF52840 DK behind an STM32U5A5) |
| Cluster simulator (test harness, not a product) | [`app/cluster_node`](app/cluster_node) | — | `native_sim` only |

Known gaps against the vision (tracked in [docs/README.md](docs/README.md#known-gaps)):

- Only `keyboard_node` reads the config blob. The mouse, dongle and coprocessor
  are configured at build time.
- Some identity and timing values are still build-time settings: the node-bus
  node ID, USB VID/PID and strings, the BLE name, and the 2.4 GHz timing
  constants.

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
- **The app** is [`remappr`](https://github.com/Wolffyx/remappr) (a external-firmware Studio
  fork). It edits the JSON, compiles it and pushes the blob.
- **The blob format** is defined in
  [`include/remappr/config_blob.h`](include/remappr/config_blob.h): a header and
  a list of tables (layers, bindings, behaviors, combos, macros, RGB, mouse,
  encoders, cluster map, link profile, autocorrect, …). Readers skip unknown
  tables, so newer configs load on older firmware where they can.
- **The control protocol** that carries the blob (and diagnostics) is the
  [universal request/response protocol](docs/universal-request-response-protocol.md).

`tools/config_compiler` and `schema/` in this repo are an older, partial
compiler kept for the CI golden test; the real one is the package above.

## Repository layout

| Path | What it is |
| --- | --- |
| [`lib/`](lib) | Pure C logic: no Zephyr calls, unit-tested on `native_sim` (behavior engine, config blob, radio protocol and link core, node protocol, crypto, …) |
| [`subsys/remappr/`](subsys/remappr) | The only code that touches Zephyr: USB/BLE HID, host-link arbiter, node bus, radio link, control plane, config store, UI, OTA |
| [`app/`](app) | One thin image per device type (table above) |
| [`include/remappr/`](include/remappr) | Public headers for `lib/` and `subsys/` |
| [`boards/shields/`](boards/shields) | Keyboard shields (matrix, LEDs) for the supported boards |
| [`snippets/`](snippets) | Build add-ons: radio over SPI, BLE, node-bus roles, failover |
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

Build an app for a board (the shield and snippets select the hardware and
transports):

```sh
west build -p always -b nucleo_u5a5zj_q remappr-firmware/app/keyboard_node \
	-S remappr-radio-spi -- -Dkeyboard_node_SHIELD=remappr_bench14
```

Run the unit tests on `native_sim` (about 90 s, about 60 % of the CPU):

```sh
remappr-firmware/tools/dev/twister.sh
```

Workspace setup details, CLion presets and the PR gate are in
[CONTRIBUTING.md](CONTRIBUTING.md). Talk to a running device with
[`tools/control_cli`](tools/control_cli/README.md).

## License

Apache-2.0 — see [LICENSE](LICENSE) and [NOTICE](NOTICE).
