<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Remappr firmware docs

Start with the root [README](../README.md): what Remappr is, the device types,
how configuration flows, and the repo layout. Then pick from below.

| Directory | What it holds |
| --- | --- |
| [`firmware/`](firmware/) | Current guides to how the firmware works, kept up to date |
| [`protocols/`](protocols/) | Wire protocols and formats |
| [`design/`](design/) | Design records for implemented features |
| [`standards/`](standards/) | Coding, error-handling and runtime conventions |
| [`dev/`](dev/) | Developer how-tos |
| [`hil/`](hil/) | Hardware-in-the-loop procedures and results |
| [`plans/`](plans/) | Architecture plans, roadmaps, audits and history |
| [`wiki/`](wiki/) | Source pages of the GitHub Wiki (user guides: getting started, building, flashing, release builds); push them to the repository's `.wiki.git` as they are |

## Firmware documentation

| Doc | What it covers |
| --- | --- |
| [firmware/overview.md](firmware/overview.md) | The three code tiers, the one app and its presets, hardware in devicetree and behavior in the blob, capabilities, safe mode and config slots, MCUboot and updates |
| [firmware/drivers-and-parts.md](firmware/drivers-and-parts.md) | The input drivers in `drivers/input/`, the part subsystem, and how to add a driver or part adapter |
| [firmware/transports-and-clusters.md](firmware/transports-and-clusters.md) | USB, BLE and 2.4 GHz host links, arbitration, clusters (node bus, wireless peers, election and failover) and the control plane |
| [firmware/building-and-testing.md](firmware/building-and-testing.md) | Workspace setup, building presets with boards, shields and snippets, unit tests, the cluster simulator and `control_cli` |
| [firmware/building-with-json.md](firmware/building-with-json.md) | Building a device from its JSON: board-gen bundles, `build.json`, `tools/recipe/build_from_json.py`, catalog devices, snippets, and pushing the runtime JSON→RMBC config |
| [firmware/building-on-github.md](firmware/building-on-github.md) | Building a device on GitHub Actions from a repo holding one `device.json` (or a bundle): the reusable workflow, its inputs, the zip, the template repo |
| [firmware/building-without-json.md](firmware/building-without-json.md) | Building with plain `west build`: board, preset, shield, memory map, snippets, a hand-written shield (matrix, encoders, sliders) and release builds |

## Start here

| Doc | What it covers |
| --- | --- |
| [../README.md](../README.md) | The vision, the state of each device type, config flow, layout, build and test |
| [../CONTRIBUTING.md](../CONTRIBUTING.md) | The three code tiers and their rules, workspace setup, the PR gate, style and commits |
| [../app/remappr/README.md](../app/remappr/README.md) | The one app, its presets, catalog builds, bootloader and memory map. Per image: [keyboard](../app/remappr/src/node/keyboard/README.md), [mouse](../app/remappr/src/node/mouse/README.md), [joystick](../app/remappr/src/node/joystick/README.md), [dongle](../app/remappr/src/dongle/README.md), [coproc](../app/remappr/src/coproc/README.md), [sim](../app/remappr/src/sim/README.md) |

## Protocols and formats (`protocols/`)

| Doc | What it covers |
| --- | --- |
| [protocols/universal-request-response-protocol.md](protocols/universal-request-response-protocol.md) | RUCP: the control protocol over USB, BLE and the dongle relay (framing, namespaces, verbs, fragmentation, auth) |
| [protocols/part-wire-v1.md](protocols/part-wire-v1.md) | The PART control namespace v1: parts, settings, channels, procedures |
| [protocols/remappr-app-client-firmware-spec.md](protocols/remappr-app-client-firmware-spec.md) | What the app must produce: blob tables, behavior encodings, runtime vs build-time settings |
| [protocols/keymap-dsl.md](protocols/keymap-dsl.md) | The devicetree keymap and physical-layout DSL (default keymaps in boards and shields) |
| [`config_blob.h`](../lib/config_blob/include/remappr/config_blob.h) | The RMBC blob format itself (header, table ids, per-table layouts in the decoders) |

## Design records (`design/`)

| Doc | What it covers |
| --- | --- |
| [design/part-interface-design.md](design/part-interface-design.md) | One part interface for every hardware addon |
| [design/display-part-design.md](design/display-part-design.md) | Display parts, the canvas, the screen service and host values (TBL_DISPLAY) |
| [design/slider-part-design.md](design/slider-part-design.md) | Haptic and slider parts (TBL_SLIDER) |
| [design/sleep-wake-design.md](design/sleep-wake-design.md) | Device sleep, instant wake and battery display (TBL_POWER) |
| [design/radio-channel-memory-design.md](design/radio-channel-memory-design.md) | Remembered radio channels and manual-only channel change |
| [design/node-repair-design.md](design/node-repair-design.md) | Forget the dongle and re-pair to a new one |
| [design/dongle-connect-design.md](design/dongle-connect-design.md) | Dongle self-identification and the node roster in the app |

## Standards (`standards/`)

| Doc | What it covers |
| --- | --- |
| [standards/coding-standard.md](standards/coding-standard.md) | Naming and C style |
| [standards/error-handling.md](standards/error-handling.md) | Result codes and error paths |
| [standards/module-contract.md](standards/module-contract.md) | The runtime module contract |
| [standards/diagnostics.md](standards/diagnostics.md) | The diagnostics frame (v2, 56 bytes) and its sources |
| [standards/safe-mode-and-config-slots.md](standards/safe-mode-and-config-slots.md) | Safe mode and the dual config slots |

## Developer guides (`dev/`)

| Doc | What it covers |
| --- | --- |
| [dev/adding-a-wireless-family.md](dev/adding-a-wireless-family.md) | Adding a wireless MCU family (`subsys/remappr/wireless/<family>`) |
| [dev/adding-a-radio-backend.md](dev/adding-a-radio-backend.md) | Adding a 2.4 GHz radio PHY backend |
| [dev/ide-clion.md](dev/ide-clion.md) | CLion / CMake presets |
| [dev/release-builds.md](dev/release-builds.md) | Release builds: the `remappr-release` snippet, signing keys, what it changes |

## Bench (`hil/`)

| Doc | What it covers |
| --- | --- |
| [hil/2026-10-audit-verification.md](hil/2026-10-audit-verification.md) | **The current bench checklist and results**, plus deferred findings |
| [hil/dongle-connect-bench.md](hil/dongle-connect-bench.md) | Procedure: dongle self-identification and remote pairing (not yet run) |
| [hil/control-auth-bench.md](hil/control-auth-bench.md) | Procedure: control-plane authentication (not yet run) |
| [../tests/hil/keyboard_node](../tests/hil/keyboard_node) | Keyboard bench fixtures (overlays and config fragments) |

## Plans, audits and history (`plans/`)

Architecture plans state intent; where the tree differs, the `firmware/`
guides and the code win. The older entries are kept for context and are not
maintained.

| Doc | What it covers |
| --- | --- |
| [plans/remappr_firmware_architecture_plan.md](plans/remappr_firmware_architecture_plan.md) | **The canonical architecture plan** (§0–§44): device classes, data flow, radio, protocols, config, power, testing, the feature roadmap (§43) and the JSON↔blob contract (§44). Parts marked "As built" say where the tree differs. |
| [plans/universal_modular_firmware_architecture_plan.md](plans/universal_modular_firmware_architecture_plan.md) | The "one platform, many runtime personalities" vision and its phases A–H |
| [plans/universal-node-system-plan.md](plans/universal-node-system-plan.md) | The node system: host-link arbiter, coordinator/follower clusters, forwarding modes, failover, link profiles |
| [plans/universal-device-model.md](plans/universal-device-model.md) | One `app/remappr` for every image, any device as a cluster member, a split keyboard shown as one device |
| [plans/input-layout-joystick-plan.md](plans/input-layout-joystick-plan.md) | Hardware capabilities on every image, the INPUT namespace layout verb, mouse buttons to actions, the joystick personality |
| [plans/firmware-update-plan.md](plans/firmware-update-plan.md) | User firmware updates on every device; hardware facts come from the JSON through the build, not the blob |
| [plans/device-config-plan.md](plans/device-config-plan.md) | A pushed config for the mouse, the dongle and the radio coprocessor |
| [plans/boards-and-config-plan.md](plans/boards-and-config-plan.md) | Boards catalog (`remappr_boards`) and canonical JSON config plan |
| [plans/link-speed-plan.md](plans/link-speed-plan.md) | Link latency work, including the battery and fast link profiles |
| [plans/sensor-settings-plan.md](plans/sensor-settings-plan.md) | Generic sensor settings (now the part subsystem) |
| [plans/paw3395-driver-plan.md](plans/paw3395-driver-plan.md) | The PAW3395 driver |
| [plans/test-reduction-plan.md](plans/test-reduction-plan.md) | What the 200 native test builds cost, and why cutting reruns was stopped (2026-12) |
| [plans/improvement-roadmap.md](plans/improvement-roadmap.md) | The P1–P7 roadmap from 2026-06, with a status note at the top |
| [plans/remaining-work.md](plans/remaining-work.md) | A prioritized gap list from 2026-06-21, with what has shipped since |
| [plans/initial-plan.md](plans/initial-plan.md) | The working plan used to write the v2 architecture plan |
| [plans/rucp-phase2-handoff.md](plans/rucp-phase2-handoff.md), [plans/rucp-next-session.md](plans/rucp-next-session.md) | Session handoffs from building RUCP |

## Known gaps

Where the tree does not yet match the vision (universal, modular, fully
configured by JSON). Checked against the code on 2026-11-13.

**Configuration**

- `keyboard_node`, the dongle, the mouse and the joystick read a runtime config
  blob (the joystick ignores TBL_RADIO today, audit #29). The
  radio coprocessor takes its radio settings (`TBL_RADIO`) from the main MCU's
  config over SPI. Plan and progress:
  [plans/device-config-plan.md](plans/device-config-plan.md).
- Still build-time where the vision wants runtime config: the node-bus node ID
  (`CONFIG_REMAPPR_NODE_BUS_NODE_ID`, per board or snippet); USB VID/PID and
  strings; the BLE device name; the device-info role and personality on `keyboard_node`
  (`src/kb_control.c`).
- Build-time on purpose: the 2.4 GHz TDMA timing and the channel seed. The
  dongle and every node must agree on them, so a per-device config value would
  break the link.
- The blob tables `LAYOUT`, `PROFILE`, `ALIAS` and `SECURITY` are reserved but
  not decoded, so key geometry comes only from devicetree.
- The config schema and compiler are in `remapprClientFirmware` only. CI's
  golden test decodes a blob that compiler wrote (`tests/config_blob/golden/`).

**Organization**

- `radio_local.conf` is copied in `keyboard_node`, `mouse` and `joystick`, and
  `mouse`/`joystick` share copied control and system-action code. The
  single-app redesign removes both.
- `subsys/remappr/wireless/{esp32,nxp,realtek,stm32wb}` are placeholders
  (README only).
- The personality enum covers keyboard, mouse, recovery, the dongle and the
  joystick; the radio coprocessor is not a personality (it takes its settings
  from the main MCU).
- The unified boot path (`CONFIG_REMAPPR_BOOT_SEQUENCE`) runs only where safe
  mode selects it (the U5 keyboard boards), and there the keyboard's boot ops
  have no config-load step, so TBL_PERSONALITY does not take part in boot.

**Security**

- Control-plane authentication is forced off on every keyboard board and is not
  wired on the mouse, joystick or dongle; BLE accepts any central into an empty
  slot ("Just Works"); MCUboot signs with the default development key. A
  release profile is planned (audit #37).

**Updates**

- No product image confirms an MCUboot image or serves SMP, and a main MCU
  updated past the coprocessor's SPI-link version keeps wireless down (audit
  #82, [plans/firmware-update-plan.md](plans/firmware-update-plan.md)).

**Hardware proof still owed**

- The build-only microcontrollers in the README; control-plane authentication; BLE profile
  switching; the dongle with a host in BIOS, suspend/resume and VBUS events.
  Details in the bench checklist.
