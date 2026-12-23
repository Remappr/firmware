<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Device config for the mouse, dongle and radio coprocessor — plan v0.1

Status: **approved 2026-10-12. Step 1 (the dongle) and step 2 (the radio
settings and the coprocessor) done and proven on hardware 2026-10-13. Step 3
(the mouse) done and proven on hardware 2026-10-13.** Rulings: dongle first;
the coprocessor takes its radio settings from the main MCU's config; a live
command sticks until the next COMMIT. Closes the Known gap "only `keyboard_node`
is JSON-configurable" ([docs/README.md](../README.md)).

## Where things stand

Only `app/keyboard_node` reads a config blob. The pieces it uses are already
generic:

- `lib/config_store`, `subsys/remappr/config_store` (A/B slots, CRC, monotonic
  version);
- `lib/config_blob` (format and per-table decoders);
- `subsys/remappr/control` (WRITE / VALIDATE / COMMIT / READ_CONFIG_CHUNK, one
  `activate(blob)` hook after COMMIT);
- the USB, BLE and radio-relay transports.

The keyboard-only part is the glue: which store instance, which partitions,
and which tables to apply (`kb_config.c`, `kb_control.c`).

The three other images have none of this:

| Image | Control plane | Persisted today | Settings, all build-time |
| --- | --- | --- | --- |
| mouse | none (relayed frames are queued but never read, so the dongle times out) | radio bond | nothing user-facing exists: no DPI, accel, scroll, invert or button remap |
| dongle | own relay; target 0 answers only device-info, personality map and limits | bonds, NKRO (`SET_NKRO`) | auto-pair, pair window, pair-done replay, failsafe 100 ms, roster live 1.5 s, HID submit timeout, pair button code |
| radio coprocessor | none; relays control to the main MCU over SPI | radio bond | auto-pair, keepalive, input repeats, beacon loss (header defaults), SPI credit windows |

Bugs found while mapping, fixed as part of this work:

- The mouse pairs over the radio as a **keyboard**: `radio_link.c` hardcodes
  `REMAPPR_RADIO_DEV_KEYBOARD`, so it rides the keyboard TDMA slot and the dongle
  lists it as a keyboard. The mouse slot already exists (`rl_input_owner`).
- The mouse enumerates over USB as **"Remappr Keyboard", 1209:0001**: the
  keyboard's product string and PID.
- `TBL_MOUSE` `cpi` and `auto_layer_timeout_ms` are decoded but read nowhere.

## Design

### 1. One device-config service, three users

A thin shared service (`subsys/remappr/device_config`,
`subsys/remappr/device_config/include/remappr/device_config.h`) owns what every configurable image needs:
the store instance, flash backend, scratch buffer and control core. The image
passes a descriptor: its identity, its personality, a `check(blob)` that
decodes its tables without applying them, and an `apply(blob)` (`apply(NULL)` =
the image defaults). At boot the service applies the newest stored config; on
COMMIT the control core's `activate` hook calls `apply`. If an apply still
fails, the image runs on its defaults, which is what the next boot would do.

`keyboard_node` keeps its own glue for now. Moving it onto the service is a
later, zero-behavior refactor.

### 2. Wrong-device guard

A blob says which device it is for (`TBL_PERSONALITY` byte 0). The store got
an optional content gate (`remappr_config_store_init_ex`, `accept` callback)
that runs after the structural checks on every slot at boot and on the staged
blob at VALIDATE and COMMIT. The service's gate requires the image's
personality (`remappr_config_check_personality`) and passes `check()`. A
keyboard config, a config that names no device, or an out-of-range value is
refused at VALIDATE (`ERR_INVALID`) and never becomes active; at boot a refused
slot is skipped. `REMAPPR_PERSONALITY_DONGLE = 4` took the first reserved
value. The JSON side already has `node.personality: "dongle"`.

Since then (composable nodes, phase 4) the guard is by class: a dongle still takes
only a dongle config, but a node takes a config of any node personality it can
apply ([universal device model](universal-device-model.md) §3.4).

### 3. New and extended tables (append-only)

| Table | For | Fields |
| --- | --- | --- |
| `TBL_MOUSE` v2 (8) | mouse | v1 fields; the v1 reserved flags byte becomes invert X/Y/wheel/hwheel + swap X/Y; a tail after the curve: scroll divisor (0–16), reserved, button map (8 entries, 0xFF drops). A compiler writes v1 unless a v2 field is used, so a v1-only reader keeps working (built; DPI step list dropped, see below — it came back as v3: [input-layout plan](input-layout-joystick-plan.md) §3) |
| `TBL_DONGLE` (25, new) | dongle | `set` bitmask, NKRO, pair window ms, pair-done replay ms, failsafe ms, roster-live ms, HID submit timeout ms (built) |
| `TBL_RADIO` (26, new) | any node with a radio | `set` bitmask, auto-pair, input repeats (sends per change, keyboard state and media/system alike) 1–8, keepalive ms 20–1000, beacon loss ms 200–10000 (built; 8-byte form in `include/remappr/radio_settings.h`) |

Unknown tables are already skipped by older readers, and v1 readers ignore
v2's tail.

**Stays build-time on purpose:** the dongle's auto-pair (a bench-only Kconfig
that defeats the pair button's trust-on-first-use), the TDMA timing (tick,
ticks, keyboard slot spacing and phase) and the channel seed. The dongle and
every node must agree on the last two or the link breaks, so a per-device value
is a foot-gun. Recorded in Known gaps as deliberate.

### 4. Live commands vs the saved config

`SET_NKRO` (dongle) and `SET_DPI` / `SET_ACCEL_PROFILE` / `SET_SCROLL_MODE`
(mouse) keep working as live changes and persist until the next COMMIT.
A COMMIT applies the blob's values and clears the live override. Built for
NKRO by remembering which config_version's choice was last applied: the same
config re-applied at boot leaves a later live change alone. The blob is
the saved config; a live command is a quick tweak.

### 5. Per image

**Mouse** (built, proven on the nRF52840 DK)
- Own identity: product "Remappr Mouse", PID 0x0003 (board conf), radio
  device type MOUSE (`CONFIG_REMAPPR_RADIO_DEVICE_MOUSE`, a choice in the
  radio service that `app/mouse/Kconfig` defaults to MOUSE; the link core
  already serves mouse slots).
- Control plane: vendor HID on USB, plus relayed frames over the radio, both
  served by the device-config service from the report loop
  (`src/mouse_control.c`). The service now takes legacy flat frames too, and
  has a relayed entry and an accessor for the control core.
- Config store partitions: `app/mouse/pm_static_nrf52840dk_nrf52840.yml` (the
  DK build uses Partition Manager, like the dongle).
- Motion transform in `lib/mouse` (`motion.c`): swap, inverts, DPI scaling
  from the sensor's `native-cpi` with carried remainders, the acceleration
  curve by sample speed (lookup shared with `kb_pointer.c`), scroll divisor,
  button remap. Raw deltas are gathered per input report and transformed at
  its sync.
- The DPI range comes from a `remappr,mouse` devicetree node (native-cpi,
  cpi-min/max/step); without it the mouse does not scale and refuses SET_DPI.
  Scaling is in software; a sensor driver that sets its own resolution is a
  later change.
- MOUSE verbs: GET_MOTION_CONFIG, SET_DPI, SET_ACCEL_PROFILE (0 flat, 1 the
  config's curve), SET_SCROLL_MODE (0 normal, 1 inverted). A live tweak is
  stored with the config_version it was made under (settings
  `remappr/mouse/live`), survives a reboot, and is dropped when a different
  config becomes active.
- A COMMIT that changes the button map releases every held button first.
- Applies `TBL_RADIO`.
- Bench result: pairs as personality 2; config pushes over USB and through
  the dongle; DPI, curve, swap, inverts, scroll divisor and button map exact
  on injected input; a live SET_DPI (direct or relayed) survives a reboot and
  the next COMMIT clears it; a held button is released on a map change.
- A relayed push erases the config slot while the radio runs on the same
  chip. A whole-page erase stalled the CPU long enough to drop the link and
  lose the reply, so Nordic radio images erase in short slices
  (`SOC_FLASH_NRF_PARTIAL_ERASE`, defaulted in the wireless family Kconfig).
- Dropped from the first table sketch: the DPI step list. Nothing on the mouse
  cycles DPI yet; it needs a button-to-action binding, which is its own step.

**Dongle**
- Config store partitions pinned in `pm_static_nrf52840dongle_nrf52840.yml`
  (2 × 8 KiB right above settings; the DK build got its own `pm_static`).
- Target-0 COMMON config verbs go to a control core instead of `ERR_CMD`.
  Device info reports personality DONGLE and the active config version.
- Apply `TBL_DONGLE`. Default when no config is stored = today's Kconfig
  values, so an unconfigured dongle behaves exactly as now.

**Radio coprocessor**
- No store of its own: the main MCU owns the config (split tier, §13).
- New SPI link opcode `SET_RADIO_CONFIG` (0x1E) carries the 8-byte
  `TBL_RADIO` form. It is gated on a new caps bit, `CAP_RADIO_CONFIG`, so a
  coprocessor without it never sees the verb and keeps its defaults. The main
  MCU sends it once per link negotiation (so a coprocessor reset gets it
  again), and on every COMMIT. With no `TBL_RADIO` it still sends the
  defaults, so a main reboot undoes settings a coprocessor kept. (Built.)
- `keyboard_node` applies `TBL_RADIO` locally on a single-chip radio build, and
  forwards it on a split build, through one call,
  `remappr_radio_apply_settings()`. It may run before `remappr_radio_init()`;
  the radio service keeps the settings. (Built.)
- Auto-pair only arms or disarms pairing while the node is unbonded, and never
  overrides an explicit pair or unpair request. The keepalive must stay below
  the dongle's failsafe with room for one lost frame; that rule spans two
  devices, so the node cannot check it.
- SPI credit windows and queue depths stay build-time (link internals, not
  user settings).

### 6. Host side (cross-repo)

Per the wire-change rule, every new verb, opcode and table is mirrored in
`protocol.ts` and `control_cli.py`.

- `remapprClientFirmware` compiler:
  - `node.mouse` v2 fields;
  - a new `dongle` section → `TBL_DONGLE`;
  - `node.radio` → `TBL_RADIO`;
  - emit `TBL_PERSONALITY` for `dongle`.
- Matching decoders, round-trip tests, and byte-locked goldens on both sides
  (`tests/config_blob`).
- `tools/control_cli`: `--table` builders for the three tables, so the bench
  can push without the app.
- App UI (mouse page, dongle settings) is a separate step after the
  firmware and compiler land.

## Order and PRs

Each step lands as its own PR with twister plus a bench check.

1. **Shared service + wrong-device guard + `TBL_DONGLE` + dongle.** Testable on
   today's bench: push a dongle config from `control_cli`, change the pair
   window and failsafe, read them back, reboot, and check bonds survive.
2. **`TBL_RADIO` + SPI `SET_RADIO_CONFIG` + coprocessor + keyboard_node.**
   Testable on today's bench: change the keepalive and beacon loss, then watch
   the link hold, and see it survive a coprocessor reset.
3. **Mouse identity fixes + control plane + `TBL_MOUSE` v2.** Needs the second
   nRF52840 DK plugged in (DK 1050257535), its buttons mapped to mouse
   buttons, and motion injected from the input shell.
4. **Compiler + `control_cli` mirrors** for each step, done alongside it.

## Risks

- Dongle flash: the partitions have to sit clear of the Open DFU bootloader
  pages. The current `pm_static` comment explains why; keep the new partitions
  below 0xe0000.
- A mouse switching from the keyboard slot to the mouse slot changes its radio
  timing. Ran on hardware 2026-10-13: pairing, relayed control and input all
  work in mouse slots. Motion lost about 15% of samples on a busy bench: the
  link cleared a frame's deltas when it was sent, so an unACKed frame lost
  them. Fixed separately: the link keeps the sealed frame and re-sends it
  unchanged (`mouse_frame` in `radio_link.h`).
- An older app talking to a dongle that now has a control core: GET_LIMITS and
  device info change. That is additive: `has_active` goes from 0 to 1, and
  `max_config_bytes` from 0 to non-zero.
