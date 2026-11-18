<!-- SPDX-License-Identifier: Apache-2.0 -->
# Remappr firmware docs

Start with the root [README](../README.md): what Remappr is, the device types,
how configuration flows, and the repo layout. Then pick from below.

## Start here

| Doc | What it covers |
| --- | --- |
| [../README.md](../README.md) | The vision, the state of each device type, config flow, layout, build and test |
| [../CONTRIBUTING.md](../CONTRIBUTING.md) | The three code tiers and their rules, workspace setup, the PR gate, style and commits |
| `../app/remappr/src/*/README.md` | One per device image (presets of [app/remappr](../app/remappr/README.md)): [keyboard](../app/remappr/src/keyboard/README.md), [mouse](../app/remappr/src/mouse/README.md), [joystick](../app/remappr/src/joystick/README.md), [dongle](../app/remappr/src/dongle/README.md), [coproc](../app/remappr/src/coproc/README.md) (in [app/remappr](../app/remappr/README.md)), [cluster_node](../app/cluster_node/README.md) |

## Architecture

| Doc | What it covers |
| --- | --- |
| [remappr_firmware_architecture_plan.md](remappr_firmware_architecture_plan.md) | **The canonical architecture plan** (§0–§44): device classes, data flow, radio, protocols, config, power, testing, the feature roadmap (§43) and the JSON↔blob contract (§44). Parts marked "As built" say where the tree differs from the plan. |
| [universal_modular_firmware_architecture_plan.md](universal_modular_firmware_architecture_plan.md) | The "one platform, many runtime personalities" vision and its phases A–H (built; see Known gaps for the boot path). |
| [universal-node-system-plan.md](universal-node-system-plan.md) | The node system: host-link arbiter, coordinator/follower clusters, mode A/B forwarding, failover, link profiles. Overrides the architecture plan's node-system sections. Phases N0–N6 shipped. |
| [universal-device-model.md](universal-device-model.md) | **Draft v0.2 for review (questions ruled):** one `app/remappr` for every image, any device as a cluster member, a split keyboard shown as one device. Extends the node system plan; no code until approved. |
| [input-layout-joystick-plan.md](input-layout-joystick-plan.md) | **Active plan:** hardware capabilities on every image, a layout verb for every device type (INPUT namespace), mouse buttons to actions, and the joystick personality. |
| [audit-2026-11.md](audit-2026-11.md) | **The November 2026 audit**: 82 findings grouped by fix PR, with confidence and status, plus the areas left for a later audit. |
| [firmware-update-plan.md](firmware-update-plan.md) | Plan (no code yet) for user firmware updates on every device, including D15: hardware facts come from the JSON through the build, not the blob. |
| [device-config-plan.md](device-config-plan.md) | **Active plan:** a pushed config for the mouse, the dongle and the radio coprocessor. Firmware and compiler done and proven on hardware (steps 1–3); the app pages for the dongle and the mouse remain. |

## Protocols and formats

| Doc | What it covers |
| --- | --- |
| [universal-request-response-protocol.md](universal-request-response-protocol.md) | RUCP: the control protocol over USB, BLE and the dongle relay (framing, namespaces, verbs, fragmentation, auth). |
| [keymap-dsl.md](keymap-dsl.md) | The devicetree keymap and physical-layout DSL (default keymaps in boards and shields). |
| [remappr-app-client-firmware-spec.md](remappr-app-client-firmware-spec.md) | What the app must produce: blob tables, behavior encodings, runtime vs build-time settings. An inventory from 2026-06-21 with a list of changes since at the top. |
| [part-wire-v1.md](part-wire-v1.md) | The PART control namespace v1: parts, settings, channels, procedures. |
| [`include/remappr/config_blob.h`](../include/remappr/config_blob.h) | The RMBC blob format itself (header, table ids, per-table layouts in the decoders). |

## Standards

| Doc | What it covers |
| --- | --- |
| [standards/coding-standard.md](standards/coding-standard.md) | Naming and C style |
| [standards/error-handling.md](standards/error-handling.md) | Result codes and error paths |
| [standards/module-contract.md](standards/module-contract.md) | The runtime module contract |
| [standards/diagnostics.md](standards/diagnostics.md) | The diagnostics frame (v2, 56 bytes) and its sources |
| [standards/safe-mode-and-config-slots.md](standards/safe-mode-and-config-slots.md) | Safe mode and the dual config slots |

## Developer guides

| Doc | What it covers |
| --- | --- |
| [dev/adding-a-wireless-family.md](dev/adding-a-wireless-family.md) | Adding a wireless MCU family (`subsys/remappr/wireless/<vendor>`) |
| [dev/adding-a-radio-backend.md](dev/adding-a-radio-backend.md) | Adding a 2.4 GHz radio PHY backend |
| [dev/ide-clion.md](dev/ide-clion.md) | CLion / CMake presets |
| [dev/release-builds.md](dev/release-builds.md) | Release builds: the `remappr-release` snippet, signing keys, what it changes |

## Bench (hardware-in-the-loop)

| Doc | What it covers |
| --- | --- |
| [hil/2026-10-audit-verification.md](hil/2026-10-audit-verification.md) | **The current bench checklist and results**, plus deferred findings |
| [hil/dongle-connect-bench.md](hil/dongle-connect-bench.md) | Procedure: dongle self-identification and remote pairing (not yet run) |
| [hil/control-auth-bench.md](hil/control-auth-bench.md) | Procedure: control-plane authentication (not yet run) |
| [../tests/hil/keyboard_node](../tests/hil/keyboard_node) | keyboard bench fixtures (overlays + config fragments) |

## Design records (implemented)

| Doc | What it covers |
| --- | --- |
| [node-repair-design.md](node-repair-design.md) | Forget the dongle and re-pair to a new one |
| [dongle-connect-design.md](dongle-connect-design.md) | Dongle self-identification and the node roster in the app |

## Design records (parts, power, radio)

| Doc | What it covers |
| --- | --- |
| [design/part-interface-design.md](design/part-interface-design.md) | One part interface for every hardware addon |
| [design/display-part-design.md](design/display-part-design.md) | Display parts, the canvas, the screen service and host values (TBL_DISPLAY) |
| [design/slider-part-design.md](design/slider-part-design.md) | Haptic and slider parts (TBL_SLIDER) |
| [design/sleep-wake-design.md](design/sleep-wake-design.md) | Device sleep, instant wake and battery display (TBL_POWER) |
| [design/radio-channel-memory-design.md](design/radio-channel-memory-design.md) | Remembered radio channels and manual-only channel change |
| [sensor-settings-plan.md](sensor-settings-plan.md) | Generic sensor settings (now the part subsystem) |
| [paw3395-driver-plan.md](paw3395-driver-plan.md) | The PAW3395 driver |

## Plans and history

Kept for context; not maintained.

| Doc | What it covers |
| --- | --- |
| [improvement-roadmap.md](improvement-roadmap.md) | The P1–P7 roadmap from 2026-06, with a status note at the top |
| [remaining-work.md](remaining-work.md) | A prioritized gap list from 2026-06-21, with a list of what has shipped since |
| [plan/initial-plan.md](plan/initial-plan.md) | The working plan used to write the v2 architecture plan |
| [plan/rucp-phase2-handoff.md](plan/rucp-phase2-handoff.md), [plan/rucp-next-session.md](plan/rucp-next-session.md) | Session handoffs from building RUCP |

`vendor-device-k5v2-port-plan.md`, when present, is a draft port plan that has not
been committed yet.

## Known gaps

Where the tree does not yet match the vision (universal, modular, fully
configured by JSON). Checked against the code on 2026-11-13. Code defects are
listed in [audit-2026-11.md](audit-2026-11.md).

**Configuration**

- `keyboard_node`, the dongle, the mouse and the joystick read a runtime config
  blob (the joystick ignores TBL_RADIO today, audit #29). The
  radio coprocessor takes its radio settings (`TBL_RADIO`) from the main MCU's
  config over SPI. Plan and progress:
  [device-config-plan.md](device-config-plan.md).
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

- `app/cluster_node` is a simulator harness among the product apps.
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
  #82, [firmware-update-plan.md](firmware-update-plan.md)).

**Hardware proof still owed**

- The build-only microcontrollers in the README; control-plane authentication; BLE profile
  switching; the dongle with a host in BIOS, suspend/resume and VBUS events.
  Details in the bench checklist.
