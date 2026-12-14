<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Firmware overview

Remappr is one Zephyr-based firmware for keyboards, mice, joysticks, 2.4 GHz
dongles and radio coprocessors. This page explains how the tree is laid out and
the few ideas every part of it follows. The other guides go deeper:
[drivers and parts](drivers-and-parts.md),
[transports and clusters](transports-and-clusters.md),
[building and testing](building-and-testing.md).

## Three code tiers

| Tier | Path | What it may do |
| --- | --- | --- |
| Pure logic | `lib/` | Plain C with no Zephyr, devicetree or RTOS calls and no `malloc`. Time, flash and randomness are passed in by the caller. Each module has a `native_sim` test suite under `tests/`. |
| Services | `subsys/remappr/` | The only tier that talks to Zephyr: USB, BLE, UARTs, flash, threads, devicetree. Each service drives a `lib/` core on real hardware. |
| Image | `app/remappr/` | One app for every image. It picks services and wires them together, with as little logic as possible. |

Out-of-tree input drivers live in `drivers/input/` and devicetree bindings in
`dts/bindings/`. Public headers sit next to the module that implements them
(`<module>/include/remappr/x.h`) and are always included as `<remappr/x.h>`;
the build refuses two public headers with the same name. Headers shared by
several modules are in `include/remappr/`. The tier rules are in
[CONTRIBUTING.md](../../CONTRIBUTING.md).

## One app, many presets

`app/remappr` builds every image. A preset picks one with
`-DFILE_SUFFIX=<preset>`, which selects `prj_<preset>.conf`, the matching
board overlays and the sysbuild config:

| Preset | Image | Sources |
| --- | --- | --- |
| `keyboard` | Keyboard node: standalone, or a cluster coordinator or follower | `src/node/keyboard/` |
| `mouse` | Mouse | `src/node/mouse/` |
| `joystick` | Gamepad or flight stick | `src/node/joystick/` |
| `dongle` | 2.4 GHz USB dongle | `src/dongle/` |
| `coproc` | Radio coprocessor: the radio half of a split device, driven over SPI | `src/coproc/` |
| `sim` | Cluster simulator node on `native_sim` (a test harness) | `src/sim/` |

Keyboard, mouse and joystick are functions of one node runtime (`src/node/`).
Its `main.c` is the only `main()` of those images: it boots the chosen function
through `remappr_boot_run()` and runs its loop. See
[app/remappr/README.md](../../app/remappr/README.md).

## Hardware in devicetree, behavior in the blob

The firmware separates what a device *is* from what it *does*:

- **Hardware is described in devicetree.** Pins, matrices, sensors, LEDs,
  radios, node-bus ports and memory maps come from the board, a shield and
  overlays. No C file names a pin or a board. A device described in JSON goes
  through board-gen, which emits the shield and memory map the build consumes.
- **Behavior is a config blob.** Keymap, layers, behaviors, combos, macros,
  lighting, part settings, link profile and cluster roles live in an `RMBC`
  blob. The app compiles a JSON config into the blob and pushes it over the
  control plane. The firmware never parses JSON: it validates the blob, decodes
  it, and refuses one it cannot honor. Readers skip unknown tables, so the
  format grows by adding tables. The format is defined in
  [`config_blob.h`](../../lib/config_blob/include/remappr/config_blob.h).
- **Only what is configured is built.** Kconfig and devicetree decide which
  services, behaviors and buffers an image contains; CI checks image size and
  that unconfigured symbols are absent.

## Capabilities

Each board declares what it physically supports as a capability bitmask
(`lib/capabilities`, filled from devicetree by `subsys/remappr/capabilities`).
Config validation checks a blob against it, so a config can never ask for
hardware the board lacks. The control plane reports capabilities so the app
offers only what the device can do.

## Config storage, safe mode and recovery

`subsys/remappr/config_store` keeps two config slots (`config_a_partition`,
`config_b_partition`). A new blob is staged into the inactive slot and becomes
active only when it is complete and valid, so a failed push leaves the old
config running. A compiled-in factory blob and a safe recovery keymap back them
up.

Safe mode protects against a config that crash-loops the device. A boot-attempt
counter in retained RAM trips the device into a recovery personality after
repeated unconfirmed boots, or straight away when the safe-boot button is held.
Recovery brings up only the USB control channel, the config store and a small
built-in keymap, so a host can always push a good config. Details:
[safe mode and config slots](../standards/safe-mode-and-config-slots.md).

## Bootloader and updates

Every hardware image builds with MCUboot by default (sysbuild option
`SB_CONFIG_REMAPPR_MCUBOOT`). The memory map is passed as config
(`-DREMAPPR_FLASHMAP=<overlay>` or `<controller>[:<map>]` from the boards
module), never hardcoded, and is applied to both MCUboot and the app.

Updates reach a device several ways, all reported by the device so the app can
pick one: MCUboot's own USB DFU mode (opt-in), a chip's ROM bootloader, or the
update path through the control plane and the dongle relay. In a cluster the
coordinator can flood a bootloader command over the node bus so every member
enters DFU in the same window (`subsys/remappr/ota`). A release build
(`-S remappr-release`) turns on control-plane authentication and the watchdog
and expects your own signing key; see
[release builds](../dev/release-builds.md). The full design is in the
[firmware update plan](../plans/firmware-update-plan.md).

## Runtime modules and boot

Services that run at runtime follow one module contract
([module contract](../standards/module-contract.md)): a module registers itself
with the module manager and starts only when enabled. The boot path
(`subsys/remappr/boot`, `remappr_boot_run()`) runs the image's boot steps in
order; where safe mode is built in, it decides first whether this boot comes up
normally or in recovery. Errors use negative
result codes ([error handling](../standards/error-handling.md)); runtime state
is visible through the diagnostics frame
([diagnostics](../standards/diagnostics.md)).
