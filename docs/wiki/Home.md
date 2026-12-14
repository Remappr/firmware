<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Remappr Firmware

Remappr is one modular firmware platform for many kinds of input devices:
keyboards, mice, joysticks, 2.4 GHz dongles, radio coprocessors, and the split
or clustered devices built from them. It runs on Zephyr (through the nRF
Connect SDK), so it is not tied to one chip or one board: a device is any board
Zephyr supports that has the peripherals its role needs.

Three ideas shape it:

- **One platform, many devices.** Every device type is built from the same app
  (`app/remappr`); a *preset* picks which image you get.
- **Hardware is described, not coded.** Pins, matrices, LEDs, sensors and
  radios come from devicetree (a board and a shield), never from constants in C.
- **Behavior is configured, not compiled.** Keymap, layers, behaviors, combos,
  macros, lighting and cluster roles come from a JSON config that the Remappr
  app compiles into a binary blob (`RMBC`) and pushes to the running device. No
  rebuild needed to change what a device does.

## Pick your path

| I want to… | Read |
| --- | --- |
| Set up a workspace and toolchain | [[Getting Started|Getting-Started]] |
| Build a device described in JSON (catalog devices, board-gen bundles) | [[Building With JSON|Building-With-JSON]] |
| Build with plain `west build`, or describe my own hardware by hand | [[Building Without JSON|Building-Without-JSON]] |
| Flash a board, push a config, talk to a live device | [[Flashing and Configuration|Flashing-and-Configuration]] |
| Ship a device: release profile and signing keys | [[Release Builds|Release-Builds]] |

## Device types

| Preset | Device | Status |
| --- | --- | --- |
| `keyboard` | Keyboard node: standalone, or coordinator / follower in a cluster | Proven on hardware |
| `mouse` | Mouse | Proven on hardware |
| `joystick` | Gamepad or flight stick | Builds; not yet on hardware |
| `dongle` | 2.4 GHz USB receiver | Proven on hardware |
| `coproc` | Radio coprocessor (the radio half of a split device) | Proven on hardware |
| `sim` | Cluster simulator node (test harness on `native_sim`) | Runs in CI |

Tested microcontrollers: STM32U5A5, STM32U575 and nRF52840 on hardware;
nRF54LM20A and nRF54L15 build in CI.

## Where things live

- Source: the [firmware repository](https://github.com/Wolffyx/Ramappr-firmware).
- In-repo docs: [`docs/README.md`](https://github.com/Wolffyx/Ramappr-firmware/blob/main/docs/README.md)
  (architecture, protocols, design records, developer how-tos).
- This wiki's source pages are `docs/wiki/` in the repository; edits go
  through pull requests there.

## License

Remappr Firmware is licensed `GPL-3.0-or-later WITH GPL-3.0-linking-exception`.
The exception lets you link the firmware with Zephyr, the nRF Connect SDK, STM32
HAL and other silicon-vendor SDK, HAL or radio libraries from a Zephyr or vendor
west workspace and convey the result. See
[LICENSE](https://github.com/Wolffyx/Ramappr-firmware/blob/main/LICENSE),
[LICENSE-EXCEPTION](https://github.com/Wolffyx/Ramappr-firmware/blob/main/LICENSE-EXCEPTION)
and [NOTICE](https://github.com/Wolffyx/Ramappr-firmware/blob/main/NOTICE).
