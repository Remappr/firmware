<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Universal Device Model — one app, any device, clusters shown as one device

Status: **APPROVED v0.2** (2026-11-14, PR #169). Phases D1–D7 build from this
document. Line anchors were checked against `main` after the November audit
merges (PRs #167–#188); they drift as the phases land, so re-check before
relying on one.

**v0.2 changes.** Brought in line with the merged audit (release profile, KBD_EXT
usages, GET_LIMITS feature bits, the client's stable node identity, board-gen
reach). Added the areas v0.1 left out: cluster power (§5.8), version skew
(§5.9), event timing across members (§5.10), uplink failover safety (§5.4),
relay security (§7.3), blob gating (§7.8), migration of shipped devices (§3.5),
the board-gen contract for a split (§3.6) and latency measurement (§11.1). The
open questions of v0.1 are ruled (§13).

This document extends [universal-node-system-plan.md](universal-node-system-plan.md)
(v1.3, "the node plan" below). Where the two conflict, this one wins. It:

- **supersedes node plan §1.6** ("Scope: wired-bus clusters") and **Appendix A.6**
  ("Mode A / election over 2.4 GHz"): wireless cluster members are in scope (§5,
  §6, §8);
- **implements the node plan's reserved §7 "node-bus relay leg"**: an app attached
  to one member reaches every other member's control plane (§7.3);
- builds on RUCP ([../protocols/universal-request-response-protocol.md](../protocols/universal-request-response-protocol.md)),
  in particular the §6.2 step 3 node-bus hop, which this document makes real and
  extends through the dongle without changing the dongle (§7.4).

---

## 0. Status, scope and the wire rule

**What this covers.** Three user goals, ruled on 2026-11-13:

1. **One app.** `app/` collapses into a single `app/remappr` that builds every
   image: keyboard, mouse, joystick, split half, dongle, radio coprocessor. An
   image is a set of devicetree parts, a set of host functions and a role. The
   old app directories become presets and are deleted once each preset is
   proven on hardware.
2. **Any device can be a cluster member.** A keyboard, mouse, joystick, numpad or
   trackball can join a cluster. Members link over UART, SPI, I2C, a 2.4 GHz
   peer link, a BLE peer link, or both through the dongle.
3. **A split keyboard is a cluster that the host app shows as ONE device.** Both
   halves run the same image. The app shows one row with the halves inside it,
   even when the halves connect to the PC separately.

**What it does not cover.** Audio, MIDI, stream-deck, sim gear and pen/touch are
in the Later roadmap (§12) only. Fix work from the November audit
(PR #167 and PR #178) has landed:
firmware #167–#188 on `main`, client #124–#135 and app #215–#220 on the host
branches. Two audit items stay bench-gated and are not part of this plan:
#49 (split-tier SPI pacing) and #76 (workqueue and main stack sizes).

**The wire rule** (unchanged from node plan §1.3, restated because every section
below leans on it):

- Every wire change is **append-only**: new packet types, new verbs, new tails,
  new namespaces. No existing value is renumbered or reinterpreted.
- Every optional feature is **gated by a capability bit** (node-bus HELLO `caps`,
  RUCP manifest), never by a version bump.
- **Absent means today.** A peer that does not set the bit, or a blob that does
  not carry the table, gets exactly today's behavior and today's bytes.

---

## 1. Invariants

These hold across every phase. A design choice that breaks one is wrong.

1. **One app; an image carries only what its configuration uses.**
   `app/remappr` builds every image, and generality costs nothing on an image
   that does not use it, in flash, RAM or storage:
   - **Code and includes.** Every feature, part, function, transport, table
     handler and control namespace is behind a Kconfig symbol or a devicetree
     node. Its sources build only when enabled (`zephyr_library_sources_ifdef`,
     `add_subdirectory_ifdef`), and its headers are pulled in only under the same
     guard (`IS_ENABLED()`, `DT_HAS_COMPAT_STATUS_OKAY()`), so a disabled feature
     adds no code, no rodata and no include.
   - **RAM.** Buffers, queues, pools and tables are sized from the build's
     configuration (devicetree counts, Kconfig maxima such as the roster cap,
     layer count, key count), never from one worst case shared by every device.
   - **Storage.** A settings subtree, config slot or flash partition exists only
     when its feature is on, and partition sizes are set per preset and board.
   - **Enforced in CI** (the hardware job, landed in D2): `tools/ci/size_report.py
     --budget tools/ci/size_budget.json` fails an image that grows past its
     budget (measured size + 1 KiB ROM / 256 B RAM; rewritten with
     `--write-budget` after a deliberate growth), and
     `tools/ci/symbol_absence.py` fails one whose disabled features still leave
     symbols in the ELF (rules in `tools/ci/symbol_rules.txt`: a Kconfig symbol
     and the ELF symbols its feature defines).

   Presets pick the symbols.
2. **Hardware is build-time; the blob is behavior.** Ruling D15
   (`docs/plans/firmware-update-plan.md`, "Hardware stays in the build"): pins, matrix,
   buses, driver chips, LED and key counts and layout come from the product JSON
   through board-gen into the devicetree. The RMBC blob carries keymap,
   behaviors, timings and settings only. This document adds no hardware fact to
   the blob. Cluster identity and side live in settings, not in the blob (§5.1).
3. **Any node can be a cluster member.** Membership is not a keyboard feature.
   Any image with a cluster link port and the cluster runtime can join.
4. **The dongle stays dumb.** The dongle has no cluster concept: no cluster id,
   no member table, no grouping. It keeps doing what it does today — per-pipe
   bonds, OR-merge of keyboard reports (`lib/dongle_hub/hub.c:21-22`), RUCP relay
   by pipe short-id. Grouping comes from the nodes (§7.5).
5. **Latency budgets are unchanged** (node plan §1.2): wired member → coordinator
   → USB adds **< 2 ms**; the radio path adds **< 5 ms p99**. A new transport
   ships only after it is measured against its budget (§8, §10 D6).
6. **Hardware-proven paths keep their bytes.** Radio pairing, RUCP, SPI link v2,
   node-bus framing and the dongle relay are unchanged on the wire unless a
   section below says otherwise, and every such change is append-only.
7. **A shipped device keeps its state.** Moving code into `app/remappr` and
   `subsys/remappr/device_runtime` changes no settings key, no config-store
   slot layout and no MCUboot image identity, or it migrates them (§3.5).
8. **Release builds are never weaker.** Every image built from `app/remappr`
   with the `remappr-release` snippet gets the same build-stopping checks the
   keyboard has today (§4.3).

---

## 2. The model

Eight concepts. Each names what exists today and what changes.

### 2.1 Node

A node is one MCU running one Remappr image. Its identity:

| Field | Source | Today |
| --- | --- | --- |
| **UID** | a 64-bit hash of the full `hwinfo_get_device_id()` (the source the radio pairing already uses, `subsys/remappr/radio_link/radio_link.c:798`); the STM32 id is 12 bytes, so truncating to 8 could collide (§9.4) | Node-bus HELLO sends a synthetic `{id_lo, id_hi, 0xAA, 0x55}` (`subsys/remappr/node_bus/node_bus.c:1078-1083`). Replaced by the real UID (§9.4). The same 64-bit value is the client's `NodeView.deviceId` and the app's stable device key (§7.5). |
| **Cluster id** | settings (§5.1) | none |
| **Side** | strap > config/app > inferred (§5.2) | none |
| **Function set** | build (presets) | implied by the personality enum |
| **Role** | device role + cluster role (§2.5) | `role_mgr` + node-bus election |

### 2.2 Part

A part is one piece of hardware: a matrix, encoder, motion sensor, analog axes,
slider, display, LEDs. The part subsystem (`subsys/remappr/part`,
`lib/parts/include/remappr/part.h`) already describes parts as data (settings, procedures,
metrics). This document adds one thing: **side-gated parts**. A reversible PCB or
a same-image split declares parts per side in devicetree; a part whose side does
not match is not initialized. Because side can be known late (§5.2), side-gated
parts use deferred init: the part registry holds them unsettled until side is
known, the same way `part_settle()` (`subsys/remappr/part/part.c:303`) already
holds a part until its defaults are applied.

### 2.3 Function

A function is one host interface the image exposes, with a build-time HID
descriptor and two channels: **up** (reports to the host) and **down** (output
reports, feature reports, LED state from the host).

| Bit | Function | Today |
| --- | --- | --- |
| 0 | KBD (boot + NKRO, usages 0..0xA7) | keyboard_node; usages 0x78..0xA7 ride KBD_EXT on the radio (report 0x0C) and the SPI link (`CAP_KBD_EXT`), advertised by GET_LIMITS bit 12 |
| 1 | CONSUMER | keyboard_node |
| 2 | SYSCTRL | keyboard_node |
| 3 | POINTER | mouse; keyboard with `CONFIG_REMAPPR_HID_MOUSE`; a keyboard sends it over BLE by default (`CONFIG_REMAPPR_BLE_MOUSE`, report id 4) |
| 4 | GAMEPAD | joystick |
| later | DIGITIZER, MIDI, UAC_IN, UAC_OUT, PID_FFB, VENDOR | §12 |

The function set is a build-time bitmask, and it stays build-time: the app cannot
switch a built function off at run time (ruling Q5). It replaces the personality
enum as the source of truth for what an image can send. The personality enum stays on the
wire unchanged (§3.4).

### 2.4 Pipeline

```
ingress (parts) ──► resolver (keymap, behaviors, actions) ──► function sinks ──► host link
        │                                                         │
        └── tap A: input events (mode A forward)                  └── tap B: resolved reports (mode B forward)
```

- **Tap A** is today's mode-A position forward: a follower forwards raw input
  events and the coordinator resolves them through the whole-cluster keymap
  (`REMAPPR_NODE_CAP_POSITION`, `lib/node_proto/include/remappr/node_proto_msg.h:352`).
- **Tap B** is today's mode B: a follower resolves locally and forwards resolved
  usages (`REMAPPR_INPUT_CONSUMER`, `REMAPPR_INPUT_SYSCTRL`,
  `node_proto_msg.h:99-108`).
- Both taps exist on every image that has the cluster runtime. `fwd_mode`
  (TBL_PERSONALITY) picks one per hop, negotiated by caps, as today.

### 2.5 Role

Two roles, kept apart:

- **Device role**: node, dongle, radio coprocessor, recovery (`role_mgr`).
- **Cluster role**: standalone, coordinator, follower (node-bus election,
  `subsys/remappr/node_bus/node_bus_election.c`).

Before D1 one module learned of a cluster-role change through
`remappr_node_bus_set_role_cb()`, a **single slot**: a second subscriber
silently replaced the first. Role changes are now an **observer list**, because
the host link, the uplink sink, the RGB/status UI and the cluster control
service all need it. It is a link-time list
(`REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE`, `subsys/remappr/node_bus/include/remappr/node_bus.h`), like the
config consumers: an observer costs no RAM and exists only in an image that
builds its service. Observers are called in no promised order, so one must not
depend on another having run.

### 2.6 Cluster

```
struct cluster {
    u64  id;              // §5.1
    u8   id_source;       // APP | BUILD | MINTED
    u8   mode;            // COORDINATED | ALONE
    u8   fwd_mode;        // PHYSICAL (mode A) | RESOLVED (mode B)
    u16  coordinator;     // short-id
    member members[];     // roster: short-id, uid, side, functions, link, battery
    side_map;             // side -> position base, encoder base, slider base
};
```

The roster already exists (`lib/node_proto/include/remappr/node_roster.h`, up to
`REMAPPR_ROSTER_MAX = 16` entries, `node_roster.h:52-53`). It gains the
coordinator's cluster id; each member's uid, side, function set and version ride
that member's HELLO tail instead (§9.3).

### 2.7 Cluster link

One link between two members, over any transport, behind one vtable (§8.1). The
node-bus framing (COBS + CRC, CONTROL headers, HELLO/HEARTBEAT, election,
ROUTE_UPDATE) is unchanged; only the byte pipe under it is swappable.

### 2.8 Host link

The host-link arbiter (`subsys/remappr/host_link/include/remappr/host_link.h`) picks exactly one transport
for output, by priority USB > 2.4 GHz > BLE (`host_link.h:4-10`; election uses the
same ranking, `lib/node_proto/include/remappr/node_election.h:45-48`). It gains one pseudo-sink,
**CLUSTER_UPLINK**: on a follower in coordinated mode, the uplink sink is
registered with the highest priority, so the follower's own USB/BLE/radio sinks
stay registered (and control-reachable) but carry no typing (§5.5).

---

## 3. The single app: `app/remappr`

### 3.1 Layout

```
app/remappr/
  CMakeLists.txt          one app; sources gated by Kconfig (REMAPPR_IMAGE_*)
  Kconfig                 image choice, then each image's options (src/<image>/Kconfig)
  prj_<preset>.conf       one per preset (see 3.2); sets REMAPPR_IMAGE_*
  src/node/               every input device: keyboard, mouse, joystick, split half
  src/dongle/             moved verbatim from app/dongle/src (v1)
  src/coproc/             moved verbatim from app/radio_coprocessor/src (v1)
  boards/                 <board>_<preset>.overlay / .conf: controller facts only (see below)
  pm_static_<board>_<preset>.yml   partition maps (dongle, coproc)
  sysbuild_<preset>.conf, sysbuild/   per-preset sysbuild (MCUboot, coproc sub-image)
  CMakePresets.json       merged; one preset per (image, board)
```

A preset is a Zephyr `FILE_SUFFIX`: `-DFILE_SUFFIX=<preset>` makes Zephyr (and
sysbuild, and the NCS partition manager) take `prj_<preset>.conf`,
`boards/<board>_<preset>.*`, `sysbuild_<preset>.conf` and
`pm_static_<board>_<preset>.yml` in place of the unsuffixed files. No custom
CMake picks files. Since a suffixed lookup falls back to the unsuffixed file,
every board file carries a suffix. Sysbuild names the image after the app
directory, so image-scoped arguments become `-Dremappr_<VAR>` (§3.5).

**Board data lives outside the app.** The firmware names no board. SoCs, parts,
controllers and devices are data in the `Remappr/boards` repo (west module
`remappr_boards`: `socs/`, `parts/`, `controllers/`, `devices/`); board-gen turns
a device JSON into a self-contained bundle (`boards/shields/<slug>/` plus
`<slug>.build.json` and a copy of the memory map), which
`tools/recipe/build_from_json.py` builds with `-DBOARD_ROOT=<bundle>`. How the
bench is wired (node-bus USART between two Nucleos, coproc SPIS, sim overlays)
is a test rig, kept in the firmware under `tests/rigs/`, never in `boards/`.

`src/dongle/` and `src/coproc/` move verbatim in v1: they have their own main
loops and share little with the node code, and moving them is pure churn risk.
`src/node/` is where the merge happens: keyboard_node, mouse and joystick become
one node runtime with function sinks selected by Kconfig. Landed in D2 so far:
the three moved to `src/node/{keyboard,mouse,joystick}/`, and `src/node/main.c`
is their one `main()`. It boots the node through `remappr_boot_run()`, wires the
safe-mode backend for any node that builds it, and runs the one loop: a function is
an entry of a link-time list, and the loop calls its hooks.

The functions are independent symbols (`REMAPPR_NODE_KEYBOARD` / `_MOUSE` /
`_JOYSTICK`): a preset sets one, a build may add another, and none is a configure
error. A keyboard works with a pointer (a trackball), a gamepad, or both; the build
refuses a pointer and a gamepad without a keyboard. With several functions:

- the first (keyboard, then pointer, then gamepad) boots the node, owns the one
  config descriptor and gives the personality; the function bits show them all;
- the others take their tables as config consumers and add their verbs as control
  contributors;
- positions are one numbering: matrix keys, direct buttons, a pointer's buttons,
  declared extra keys, a gamepad's buttons. A node with one input group keeps its numbers;
- a position runs its direct action, else its keymap binding, else its native control;
- one pointer report carries the sensor, the native buttons, mouse keys and a
  cluster's members.

### 3.2 Presets

| Preset | Replaces | Functions | Notes |
| --- | --- | --- | --- |
| `keyboard` | `app/keyboard_node` (landed in D2 as `src/node/keyboard/`; old dir deleted) | KBD, CONSUMER, SYSCTRL (+POINTER) | |
| `keyboard-split` | — | as keyboard + cluster runtime | same image on both halves |
| `mouse` | `app/mouse` (landed in D2 as `src/node/mouse/`; old dir deleted) | POINTER | |
| `joystick` | `app/joystick` (landed in D2 as `src/node/joystick/`; old dir deleted) | GAMEPAD | |
| `dongle` | `app/dongle` (landed in D2; old dir deleted) | (host side of the radio) | `src/dongle/` |
| `coproc` | `app/radio_coprocessor` (landed in D2; old dir deleted) | — | `src/coproc/` |
| `sim` | `app/cluster_node` (landed in D2 as `src/sim/`; old dir deleted) | per scenario | native_sim; used by `tools/cluster_sim`; role fragments `main_sim.conf`, `election_sim.conf`, `config_sync_sim.conf`, `fn_report_sim.conf` |

`app/cluster_node` was a simulator harness, and `tools/cluster_sim` its only
user. It became the one `sim` preset: each scenario is that preset plus a role
fragment and a node id, so one preset covers them all, and `tools/cluster_sim`
builds it with `-DFILE_SUFFIX=sim`.

Old app directories are deleted only after the matching preset passes its HIL
gate (§10 D2). Until then both build in CI.

### 3.3 Boot

Every image boots through `remappr_boot_run()` (`subsys/remappr/boot`) with a
generic ops table. Today the unified boot runs only where safe mode selects it:
`CONFIG_REMAPPR_SAFE_MODE_SVC` selects `CONFIG_REMAPPR_BOOT_SEQUENCE`
(`subsys/remappr/safe_mode/Kconfig:9`), and only the U5 keyboard boards enable
safe mode (`app/keyboard_node/boards/nucleo_u5a5zj_q.conf:55`,
`nucleo_u575zi_q.conf:47`). Before D1, `kb_boot_ops` had **no `.config_load`**,
so `remappr_boot_run()` never saw the stored blob and the declared personality
from TBL_PERSONALITY never took part in boot (it fell back to
`default_personality`). D1 gives every image a `.config_load` backed by the
config store. The keyboard has one now (`kb_boot_config_load`), and
`device_config` offers `remappr_device_config_open()` /
`remappr_device_config_load()` for the images on it.

Every image boots through it from D2 (ruling 2026-11-18), with the single
`main` of `app/remappr`, not in D1. `REMAPPR_BOOT_SEQUENCE` used to select the
role and module managers; the mouse and the joystick have no runtime modules,
so moving them over first would have built code they never run (invariant 1).
D2 made the module phase run only where `REMAPPR_MODULE_MGR` is built (the
runtime modules select it), then moved the mouse and the joystick onto
`remappr_boot_run()`: their config-load hook opens the store
(`mouse_config_boot_load`, `joystick_config_boot_load`), the pipeline hook
applies it. That costs them about 1.4 KB of ROM (the boot core, the config caps
check, the role resolver). The keyboards without safe mode (`kbd_dk` and the
rest) moved with them: the keyboard's hand-rolled boot is gone, its runtime
modules (the parts, RGB, haptic, OLED) start in the boot's module phase,
before the pipelines and the transports, as on the safe-mode boards, and the
role glue (`REMAPPR_ROLE_MGR_SVC`) is off on every keyboard. Every node image
now boots through `remappr_boot_run()`.

Boot checks the loaded config against the board's capabilities. A cluster
coordinator binds hardware its own board lacks (a follower's encoder or
slider), so the boot ops carry `config_extra_caps`: capabilities a config may
bind beyond the board's own. They widen the config check only; role and module
gating still see the board's own capabilities.

The module manager's `priority_class` was a reserved field ("scheduler
deferred"). The single app has more modules per image, so D2 made it order
module start: classes `REMAPPR_MODULE_P0`..`P6` (`lib/module_mgr/include/remappr/module.h`)
start low first, and modules of one class keep link order. The parts are P0
(the hardware the others read), the UI services (RGB, haptic, OLED) P4. Before,
modules started in link order, which is by name: haptic, oled, part, rgb_led.

### 3.4 Personality stays on the wire

`GET_PERSONALITY_MAP` (`subsys/remappr/control/control.c:1227`) returns
`role | personality | proto_major | ns_count | ns records | hw_caps`. That stays
byte-identical. Two append-only tails follow `hw_caps`:

```
u32 function_bits     §2.3 bitmask
u64 cluster_id        0 = not in a cluster
u8  uid_len           8
u8  uid[uid_len]      64-bit hash of the node's hwinfo device id (§9.4)
```

The `function_bits` tail landed in D2: `include/remappr/function.h` derives it
from the build (KBD, CONSUMER and SYSCTRL from the keyboard interface or the
dongle's composite device; POINTER from the USB or BLE mouse report or the
dongle; GAMEPAD from the joystick's or the dongle's gamepad interface), and
`control_cli info` / the app's `parsePersonalityMap` read it. `cluster_id` and
`uid` follow with the cluster identity (D3).

A v1 client reads up to `hw_caps` and ignores the rest. The personality value an
image reports is derived from its function set (KBD → KEYBOARD_NODE, POINTER only
→ MOUSE_NODE, GAMEPAD → JOYSTICK_NODE), so existing clients see the same value
they see today. `GET_DEVICE_INFO` stays frozen at 16 bytes (RUCP §7.1).

The personality a config declares is a label too. A node takes a config of any
node personality it can apply, and boots as what its image is; only the class
still counts: a dongle takes a dongle's config and a node a node's. The rules are
in [RUCP](../protocols/universal-request-response-protocol.md) at GET_LIMITS bit 25.

### 3.5 Migration of shipped devices

The move is invisible to a device in the field (invariant 7):

- **Settings keys stay.** The config store slots, radio bonds, channel memory
  (`remappr/dgl/chmap`, the node's channel memory), the part store
  (`remappr/part/...`), BLE bonds and the boot counter keep their settings paths.
  Code that moves keeps the key strings; a key that must change gets a one-shot
  migration with a test, the way `part_store` migrates its old keys (audit D,
  #185), and never drops a key it cannot read.
- **Image identity stays.** MCUboot image header, version scheme and the
  partition map of each preset match the old app's, so an update from an old
  image to a preset image is a normal update.
- **The `<app>_` prefix changes**, because sysbuild names the image after the
  app directory. Everything that uses it moves in D2, per preset:
  - board-gen's build line `-D<app>_SHIELD` (client #133) and its generated
    instructions;
  - `-D<app>_EXTRA_CONF_FILE` / `_CONFIG_*` args in `app/*/sample.yaml` (incl.
    the release scenarios from #180), `tests/hil/`, `tools/cluster_sim`;
  - the snippets that name an app, the CLion `CMakePresets.json`, the bench
    scripts in `bench-tools/`, and `control_cli update-dongle` / the firmware
    update tooling.

### 3.6 Board-gen contract for clusters

Hardware facts stay build-time (invariant 2), so everything a cluster member
needs in devicetree comes from the product JSON through board-gen
(`remapprClientFirmware` `board.ts`, which since #124–#133 already emits node-bus
ports, the radio chip on SPI, LED zones, displays and pin maps):

- **One JSON per product, both sides.** A split keyboard is one product JSON with
  `sides` (left/right, or N members): each side lists its controller, matrix
  pins, parts and its cluster port. Board-gen emits one shield per side and one
  shared keymap layout (the whole board), so both halves serve the same
  `GET_KEY_LAYOUT` (§7.6).
- **Cluster port and strap.** `remappr,cluster-port` (§8.2), `side-gpios` and
  `detect-gpios` are JSON fields with polarity (`activeLow`), like the status
  LED and the node-bus detect pin today.
- **Side-gated parts.** A part that exists on one side only carries
  `side: left|right` in JSON and becomes a side-gated part (§2.2).
- **Same-image split.** When both halves run one image, board-gen emits one
  shield with both sides' parts side-gated, and the strap or stored side picks
  one at boot.
- **`communication` instead of peers.** A device JSON declares how it talks:
  `nodeBus` (`role` main/follower, `transport` `usart` with automatic fallback to
  `uart` on a controller without a USART), `wireless` (`protocols`, `role:
  receiver` for a dongle, `coproc` for a radio MCU on the same board) and
  `split`/`sides`. It never lists other devices: a standalone dongle, a modular
  node and the main half of a split each get their own `device.json`, and the
  runtime (cluster roster, pairing) connects them. A device with a `coproc` or
  with sides emits one shield per image
  (`boards/shields/<slug>[_<node>]/`) and one `build.json` with an `images[]`
  entry each.
- **Controller facts come from the catalog.** Safe-boot alias, status LEDs, the
  fw-update route (retained-RAM entry, `confirm-checks`), watchdog, USB speed
  and the USB endpoint budget come from the controller and SoC data, not from
  the device JSON; board-gen fails when the budget does not fit.

---

## 4. Shared device runtime

### 4.1 `subsys/remappr/device_runtime`

Mouse and joystick each carry a copy of the same control polling, unpair,
system-action routing and input callback (`app/mouse/src/mouse_control.c` and
`app/joystick/src/joystick_control.c` differ by about 40 diff lines), and
keyboard_node has its own version of each. They move into one subsystem:

- control poll (USB/BLE/radio control RX into the dispatcher);
- unpair / forget-dongle;
- system actions (power, sleep, bootloader) routed to the host link;
- a non-blocking input callback (input queue put with `K_NO_WAIT`).

### 4.2 Keyboard onto `device_config`

The mouse, joystick and dongle already apply their config through
`subsys/remappr/device_config`. keyboard_node has its own parallel load/apply
path (`app/keyboard_node/src/kb_config.c`). D1 moves the keyboard onto
`device_config`, byte-identical in behavior, with three changes to
`device_config`:

1. **Accept-missing-personality flag.** The `device_config` store gate refuses a
   blob without TBL_PERSONALITY: `accept_for_this_device()`
   (`subsys/remappr/device_config/device_config.c:159-175`) calls
   `remappr_config_check_personality()`, which returns `ERR_MISSING` when the
   table is absent (`lib/config_blob/personality_decode.c:104-107`). The keyboard
   accepts such blobs today: its path decodes personality as optional, absent =
   unknown (`personality_decode.c:28-32`). Shipped keyboards hold blobs without
   the table, so the keyboard preset sets a flag that treats a missing table as
   "this image's own personality". Other images keep refusing.
2. **Config consumers for every keyboard table.** TBL_MOUSE, TBL_RADIO,
   TBL_AUTOCORRECT, TBL_ACTION_BINDING, role flags, the cluster PSK
   (TBL_CLUSTER_SEC), the link profile (TBL_LINK_PROFILE), `fwd_mode` and
   TBL_CLUSTER become registered config consumers (`subsys/remappr/config_consumer`)
   instead of keyboard-only code.
3. **Control contributor registry.** Each function and subsystem contributes its
   namespace handlers through one registry instead of `kb_control.c` wiring them
   by hand.

D1's gate is a byte-identical manifest: `GET_MANIFEST` and `GET_PERSONALITY_MAP`
snapshots of every image before and after must match.

### 4.3 Auth on every node image

§19 control auth runs on keyboard_node only today. The release profile (#180)
makes keyboard_node select `REMAPPR_CONTROL_AUTH_WIRED`, turns auth on in every
release build that has the control protocol, and stops the build
(`subsys/remappr/release`, FATAL_ERROR) when a fragment turns it off. The mouse,
joystick and dongle have no auth wiring, so their release builds only warn.

The shared runtime carries auth, so every node image gets it: `device_runtime`
selects `REMAPPR_CONTROL_AUTH_WIRED`, and the release checks then apply to every
node preset unchanged. Dev boards keep auth off per the standing dev ruling. The
dongle keeps its disclosed warning until it gets auth of its own. The cluster
verbs that change identity (SET_CLUSTER_ID, SET_SIDE, SPLIT, MERGE) are sealed
(§7.1), and so is every state-changing verb that arrives over the relay (§7.3).

---

## 5. Cluster

### 5.1 Cluster id

- **64-bit id + source tag** `{APP, BUILD, MINTED}`, stored in settings (not the
  blob: a pushed blob must not change which cluster a node belongs to).
- **Precedence: app > build > minted.** An app-set id beats a build-fixed id
  (`CONFIG_REMAPPR_CLUSTER_ID`), which beats a minted one.
- **Optional build lock** (ruling Q1). `CONFIG_REMAPPR_CLUSTER_ID_LOCK` (default
  n): when y, a BUILD id refuses SET_CLUSTER_ID, SPLIT and MERGE with
  `ERR_STATE`, so a vendor can lock halves together. GET_CLUSTER_INFO reports the
  lock so the app can grey the controls out.
- **Minted on first link.** A node with no id that forms a cluster link mints
  one (random 64-bit) if it wins the election; the coordinator floods its id in
  ROSTER_SYNC and members adopt it with source MINTED.
- Two clusters with different minted ids that are wired together: the elected
  coordinator's id wins and the loser re-adopts. A physical wire is enough
  (ruling Q2), unless a cluster PSK (TBL_CLUSTER_SEC) is set: then the existing
  roster MAC must match, as election and ROSTER_SYNC already require. An
  app-set or locked BUILD id never re-adopts by itself.

### 5.2 Side

Side sources, highest first:

1. **Strap pin** (`side-gpios` in devicetree): fixed by the PCB.
2. **Stored config / app**: `SET_SIDE` or the product JSON.
3. **Inferred**: the USB-half rule (the half with USB attached takes the
   product's configured USB side, left by default), or the complement of the
   peer's known side.

A reversible PCB uses one shared matrix description for both sides; side only
picks the position base.

Side is used twice:

- **Early side** (strap, stored) picks the hardware description at boot:
  side-gated parts (§2.2) init immediately.
- **Late side** (inferred) only sets the position base; side-gated parts wait in
  deferred init until it is known.

**Rulings (D7, 2026-12-08).**

- *USB attached* means USB is the active host link (enumerated, the USB sink
  picked by `remappr_host_link`). No VBUS pin: a half on a charger with no
  host is not the USB half.
- *USB side* is a build-time product fact: JSON `usbSide` → board-gen → the
  `usb-side` property of the `remappr,cluster-port` / `remappr,node-bus-port`
  node (beside `side-gpios`), left when absent. It is not in the config blob
  (§1, hardware facts are built in).
- *Complement* only when the side map has two sides, and only from a peer side
  that came from a strap, a stored side or the USB rule, never from a side
  that was itself a complement, so two halves cannot infer each other in a
  loop.
- *Remembered*: an inferred side is stored under its own key
  (`remappr/cluster/side_inf`: `u8 side, u8 flags`, bit0 = from a complement)
  and is the half's side from the next boot on (an early side, source
  INFERRED). Moving the USB cable later never swaps the halves. `SET_SIDE`
  0xFF clears the stored and the remembered side; a factory reset clears both.
  A half infers only while it has no side at all.
- *Conflict* (both halves on one side): the higher source keeps it; on a tie
  the USB half keeps it, else the coordinator. The other half runs the
  complement as its *effective* side for this session (not stored), and the
  cluster reports it (`GET_CLUSTER_INFO` flags bit2; the client warns). Both
  halves decide alone from the same inputs, so they agree without a message.
- *Side-gated parts* settle once per boot, on the first side known (early or
  late). A later change (a conflict, `SET_SIDE`, a late complement) moves the
  position base at once (the half re-sends its HELLO, the D3 re-HELLO, and the
  coordinator re-places it), but the parts switch only on the next boot.
- *Wire*: the HELLO side tail stays, but a HELLO goes only at a join and a
  re-HELLO while the USB flag changes at any time, so the side also rides the
  HEARTBEAT both ways: a side tail
  (`u8 side, u8 side_source, u8 flags`: bit0 from a complement, bit1 USB is
  this half's host link, bit2 effective side differs from the claimed one)
  after the power byte (or the status tail without it), when the sender
  advertises the new `REMAPPR_NODE_CAP_SIDE_STATUS` (bit 20). The side and
  source in it are the claimed ones; the conflict rule needs them, not the
  effective side. The HELLO carries the effective side, which places the half.
- *Built (part 1)*: "USB attached" reads the USB device state: a host set a
  configuration and the bus is not suspended, so a half whose USB carries only
  the control interface counts too. A half with a side free to infer takes a
  peer's complement before the USB rule. Only a half with a side map (the
  keyboard's) infers at all. `GET_CLUSTER_INFO` appends `u8 my_side_source`.
- *Built (part 3)*: `usb-side` is a string enum (`left`, `right`) read as its
  index, so it equals the side value. JSON `board.usbSide` is one product-wide
  field, written on every node-bus port.
- *Side-gated parts, mechanism (ruled 2026-12-08)*: a part on one side only is
  a device node marked `zephyr,deferred-init`, listed in one
  `remappr,side-parts` node (`left = <&…>; right = <&…>;`). On the first
  effective side of the boot the firmware calls `device_init()` on that side's
  list. This covers Zephyr-bound nodes too (an encoder, a panel), which take
  no property of ours.

**Part 4 rulings (D7, 2026-12-08): all six taken as recommended.**

- *P4-Q1, same-image JSON.* Recommended: keys carry `side`, `board.sides` is
  absent, and one shared `board` describes one half (one controller, one
  matrix). Every side has the same key count. Board-gen emits one shield with
  the whole-board layout and keymap (§7.6); the firmware's derived side map
  (`CONFIG_REMAPPR_KB_CLUSTER_SIDES`, §5.3) numbers the halves. Today board-gen
  refuses this shape.
- *P4-Q2, the link.* Two same-image halves cannot both be node-bus downstream
  (§8.2). Recommended: new JSON `board.clusterPorts` (`uart`, pinctrl, baud,
  `sideStrap`, `usbSide` as on node-bus ports) → `remappr,cluster-port`
  (`transport = "uart"`, `direction = "auto"`). Only a same-image board may
  use it; `board.sides` boards keep `nodeBus`.
- *P4-Q3, which parts take `side`.* Recommended: the parts board-gen emits as
  their own device node: `encoders`, `sliders`, `displays`, `sensor`,
  `haptic`. Refused, with a message, on `buttons` (they are keys), `ledZones`,
  `statusLeds` and `battery`. Refused on a `board.sides` board as today (list
  the part under its side).
- *P4-Q4, the other side's parts.* Recommended: reported absent. The part
  registry skips a part gated to the other side (no part entry, no settle
  retries, no "not ready" warning). Before the side is known a gated part
  reads as not ready, as a part powering up does today.
- *P4-Q5, no side ever.* A lone half with no strap, no stored side and no USB
  host starts no side-gated part. Recommended: no guess; one log line.
- *P4-Q6, resolving while alone.* Today the side resolves on HEARTBEAT, so a
  lone half never infers. Recommended: the USB device state change
  (configured, suspended) resolves too, from a work item.
- *Built (part 4, firmware)*: `subsys/remappr/cluster/side_parts.c`
  (`CONFIG_REMAPPR_SIDE_PARTS`, on when the devicetree has the node) starts
  the list at boot for a strapped, stored or remembered side, else on the
  first side the resolution settles; a build assert refuses a listed node
  without `zephyr,deferred-init`. The part registry's view
  (`remappr_part_count`, `remappr_part_at`) skips the other side's parts, so
  part indexes are dense; indexes shift once, when the side settles. A
  conflict that later moves the half to the complement leaves the started
  parts until the next boot (§5.2 above). `usbd.c` hands every configured,
  suspend, resume, reset and VBUS-removed message to the cluster's work item.
- *Built (part 4, board-gen)*: P4-Q3 narrowed to `encoders`, `sliders` and
  `sensor`. A display's part is its panel, which `display_part` brings up
  only at boot (`SYS_INIT`), so a late panel would stay dark; the haptic
  actuator is no device. Both refuse `side` until they can start late.
  `remappr,slider` now includes `base.yaml`, so its node takes
  `zephyr,deferred-init`. Board-gen marks a gated node with an
  `&label { zephyr,deferred-init; };` override after the emitters, so no
  emitter changes.
- *HIL (part 5, 2026-12-08)*: the U5A5 and the U575 on one board-gen
  same-image shield over usart2 (cluster port, direction auto, election), every
  key bound to nothing and an evdev grab held (0 key events). Passed: two
  strapped lefts (the coordinator keeps left, the other runs right with the
  conflict flag); distinct straps; the USB-half rule with the complement and
  the fader started on the left half only (the right half lists no slider
  part); the remembered side across a USB cable swap; a stored side over the
  coordinator's inferred one; two stored sides (the coordinator keeps it).
  Findings, fixed after the run: a joined child's re-HELLO now refreshes its
  member record and, on a new side, releases its placed range so its next
  key places it by side (the coordinator had kept the side from the join); a
  USB message resolves the side only when "USB attached" flips (a port with
  no VBUS sense reported a spurious suspend every 20 ms). Not a fault: while
  one half's USB is still enumerating, the other is the only USB half, so a
  tie broken by USB can swap for a few milliseconds and swap back.

### 5.3 Side-stable numbering

Today, mode-A self-placement numbers followers **after the coordinator's own
keys**: `kb_cluster_place()` passes the coordinator's `KB_NUM_POSITIONS` as the
floor (`app/keyboard_node/src/kb_config.c:527-583`). If the other half wins a
later election, every position renumbers and the keymap applies to the wrong
keys.

Fix: positions are **side-fixed**. The keymap is the whole board; a side → range
map gives each side a fixed position base, encoder base and slider base. The
coordinator's own keys are offset by its side's base too. A coordinator change
moves no key.

The side map is derived from the layout (each side's rows × cols in side order)
and carried in TBL_CLUSTER (table 21) for heterogeneous clusters, where the app
composes it (§7.6).

Rulings (2026-11-19, D3 part 2):

- **v2 wire.** TBL_CLUSTER v2 = the v1 header plus `u8 side_count, u8 reserved`,
  the v1 25-byte node entries unchanged, then `side_count × {u8 side, u8 rows,
  u8 cols, u8 encoder_count, u8 slider_count}` in strictly ascending side order.
  Bases are implicit: each side starts where the sides before it end, in each
  address space. A UID entry beats a side entry, which beats first fit. Hosts
  write v2 only when GET_LIMITS bit 23 is set (§7.8).
- **No v2 in the config.** The side map is derived from the build: side `s`
  starts at `s ×` this node's own positions, encoders and sliders
  (same-image split, `CONFIG_REMAPPR_KB_CLUSTER_SIDES` sides, default 2). With
  the left half coordinating this is the old numbering exactly.
- **Unknown side.** A coordinator with no side keeps the old placement (its
  keys at 0, followers first fit above them). A coordinator with a side places
  a follower of no side, an unmapped side or its own side first fit above the
  side map.
- **Own offset.** A node shifts its own keys, encoders and sliders by its side's
  base only while the active keymap covers that range; with a keymap of its own
  keys only, nothing moves. A follower forwards local positions; the
  coordinator resolves them. GET_MEMBERS `position_base` reports these bases.

### 5.4 Modes

- **Coordinated.** One coordinator resolves (mode A) or merges (mode B) and sends
  to the host. Followers register the CLUSTER_UPLINK pseudo-sink (§2.8): their
  own host links stay up for control but carry no typing.
- **Alone.** Each member resolves its own keys and sends on its own host link.
  Used when configured, and **automatically** when the uplink is not ready (no
  cluster link, link down, coordinator lost): the follower's uplink sink reports
  not-ready and the arbiter falls through to its own USB/radio/BLE sink, exactly
  as it falls from USB to the dongle today.

Mode is a cluster setting: TBL_PERSONALITY byte 3, `cluster_mode`, after
`fwd_mode` (the old reserved byte, so 0 = `AUTO`: coordinated, alone while the
uplink is down; 1 = `ALONE`: always alone), gated by GET_LIMITS feature bit 21
`CLUSTER_MODE` (§7.8).

**Failover safety** (ruling Q15). A flapping wire must not type a key twice or
leave one held:

- **Hysteresis.** A follower drops to alone only after its uplink has been
  not-ready for `CONFIG_REMAPPR_CLUSTER_FALLBACK_MS` (default 200 ms), and goes
  back to coordinated only after the uplink has been ready that long again.
- **Release on every switch.** At each switch the follower releases every held
  key on the link it leaves, and the coordinator releases that member's keys,
  the same way node-bus rule 21 releases a departed subtree today
  (`subsys/remappr/node_bus/node_bus.c:588`).
- **Arbiter semantics.** CLUSTER_UPLINK is a normal sink to the host-link
  arbiter: `ready()` is the hysteresis output, a refused report is owed or a
  stall exactly like USB's (`-EAGAIN` / `-ENOMEM` busy, #179), and it reports
  `waking()` while the coordinator's host is waking (#174), so a key typed on
  the follower wakes the PC instead of falling through.

As built (D3 part 5, ruling 2026-11-19):

- **The uplink is a sink in the arbiter** (`subsys/remappr/cluster/cluster_uplink.c`,
  `CONFIG_REMAPPR_CLUSTER_UPLINK`), priority 4, above USB. Its `ready()` is
  the hysteresis output (`remappr_cluster_hyst_step`) of "this node is a
  follower with a granted short-id and `cluster_mode` is not ALONE"; the run
  loop also steps it every pass, so the switch happens on time even with
  nothing typed, and re-drives the report at once. Its submit hands the report
  to the node-bus forwarder, which retries refused edges itself, so the arbiter
  never sees a refusal (one would count as a stall and fall through without
  the hysteresis).
- **Keys held across a switch are suppressed on the new link until pressed
  again** (ruling 2026-11-19): the old path and the new one usually end at the
  same PC, so re-pressing would type a key twice. The arbiter does it for any
  switch to or from a sink marked `isolated`; USB → dongle keeps carrying held
  keys over. The sink it leaves is released as before.
- **Mode A**: raw positions go upstream only while coordinated, and every
  switch drops the forward caches, refused positions included, so nothing
  queued before a switch goes out after it. Alone, a mode-A follower types
  through its own keymap; side-stable bases (§5.3, D3 part 2) make that the
  right part of the board.
- **`waking()` is not needed** on the uplink: its readiness does not depend on
  the coordinator's host, so a follower key never falls through while the
  coordinator's PC wakes; the coordinator's USB sink does the remote wakeup.
- **The coordinator** releases a departed member's keys by rule 21; the uplink
  only goes down with the link, so no other release is needed there.

### 5.5 Config in a linked cluster

Both paths, as ruled:

- **Coordinator CONFIG_SYNC.** The node-bus already replicates the config:
  HEARTBEAT carries the config identity and a node holding an older blob pulls it
  (`CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC`, `subsys/remappr/node_bus/Kconfig:58-69`).
  It is off by default and enabled only in `app/remappr/config_sync_sim.conf`
  and `tests/node_bus`. D3 makes it work on real images: the replicated blob
  goes through the same store gate and COMMIT path as a pushed blob, and
  persists. The coordinator sends a member only tables its GET_LIMITS feature
  bits accept (§5.9); a member that cannot take the blob keeps its own and the
  app is told.
- **App push per member.** The app can push a blob to any member, through
  CLUSTER.RELAY (§7.3) when the member is not directly attached. A member that
  receives a push from the app keeps it; the coordinator's next heartbeat then
  sees a different identity and the app decides which wins (the app pushes the
  same blob to all members in the normal flow).

Rulings (2026-11-19, D3 part 6):

- **The gate is the member's.** Every member pulls the same blob; its own
  device_config gate (class of device, then every table's check) decides, as for
  a pushed blob (`remappr_device_config_adopt()`). A blob it cannot take is
  latched, it keeps its own config, and NS_CLUSTER event `CONFIG_REFUSED` (0x04:
  u16 short_id, u8 9, u32 version, u32 crc, u8 reason) tells the app: another
  device, a table it cannot apply, too big
  (`CONFIG_REMAPPR_NODE_BUS_CONFIG_MAX_BYTES`), another firmware major, or not
  stored. No per-member blobs, so every member's identity can equal the
  coordinator's.
- **A synced blob's role and `cluster_mode` do not apply.** A member records
  that its active config came from the coordinator (settings
  `remappr/cluster/synced`); it then keeps its own role (build, election) and
  runs `cluster_mode` AUTO. A direct host push clears the mark.
- **Authenticated identity.** With a cluster PSK, ROSTER_SYNC (MAC'd) carries
  the coordinator's `u32 config_version, u32 config_crc` (flags bit 1, after the
  cluster tail) and a member adopts only that identity; the chunks are checked
  against its CRC. Without a PSK the wire is trusted, as for the roster.
- **Where it lives.** The node bus serves and adopts through a config source
  (`remappr_node_bus_set_config_src()`): the keyboard registers device_config
  and adopts on its run loop; the private RAM store is built only for images
  without a store (cluster_sim, tests).

### 5.6 Join

- **Wired: automatic.** Plug the halves together; they elect and adopt one id.
- **Wireless: a pair action.** A wireless member joins only after a pair action
  on both sides and the cluster key (TBL_CLUSTER_SEC PSK) matches. The pair
  action is both (ruling Q7): the existing radio pair binding on each half, and a
  "Pair halves" button in the app that starts it on both through the relay.
- **Factory reset of one member** (ruling Q11) clears its cluster id and side
  with its other settings. A wired member rejoins on the next link (automatic
  join); a wireless member needs the pair action again.
- **App split / merge.** `CLUSTER.SPLIT` makes a member leave and mint its own id;
  `CLUSTER.MERGE` gives a set of members one id (§7.1).

### 5.7 Dongle-only

When both halves bond to the dongle directly and have no link between them:

- each half runs **alone** and sends its own reports;
- the dongle OR-merges keyboard reports per pipe as it does today
  (`lib/dongle_hub/hub.c:21-22`), so typing across halves works;
- the app reads `cluster_id` from each node through the dongle relay and groups
  them (§7.5). The dongle learns nothing new.

Mode-A features that need one resolver (a layer key on the left half affecting
the right) do not work in this topology unless the halves are also linked (§6
row 5).

The roster cap is `REMAPPR_ROSTER_MAX` (Kconfig, default 16, ruling Q6). In this
topology the dongle's free pipes (7) are the limit; members beyond that need a
wired or peer link to a bonded member.

### 5.8 Power

Ruling Q8: configurable per cluster (`cluster_power` in TBL_PERSONALITY,
append-only), with these defaults:

- **Wired cluster: the coordinator decides.** The coordinator runs the only idle
  clock and sends its level (ACTIVE / IDLE / SLEEP / OFF) in HEARTBEAT; members
  follow it. Any member's input counts as activity, and a key held on any member
  keeps the cluster awake (audit #63's held count, summed over the roster). A
  follower keypress while the cluster sleeps wakes the coordinator over the link.
- **Wireless members: each its own clock.** Each member keeps its own power
  clock (battery budgets differ); HEARTBEAT carries an `activity | held` flag, and
  a coordinator never sleeps while a member reports held.
- **Battery.** Each member reports its own SOC in BATTERY_STATE (§9.3) and in
  GET_MEMBERS; the app shows it per member.
- **Host suspend.** A key typed on a follower while the PC is suspended goes to
  the coordinator, whose USB sink asks for remote wakeup (`waking()`, §5.4).

Part 7 rulings (2026-11-19):

- `cluster_power` is TBL_PERSONALITY byte 4: 0 AUTO (FOLLOW on a wired link,
  OWN on a wireless one; every cluster link today is wired), 1 FOLLOW, 2 OWN.
  GET_LIMITS bit 22 CLUSTER_POWER. Unlike `cluster_mode`, a synced blob's
  `cluster_power` is adopted: it is a per-cluster setting, and a mismatch is safe
  because the coordinator honours HELD in both policies.
- Wire: behind caps bit 19 the HEARTBEAT carries one byte after the status tail,
  bits 0–1 the sender's applied level, bit 2 HELD. Upstream HELD = the sender's
  own holds or any child's HELD; downstream the level is the sender's applied
  level, so a multi-hop cluster follows hop by hop.
- The coordinator counts every node-bus input as activity and each child's HELD
  as one hold, released when the child departs.
- A FOLLOW member follows the parent's level only while it is coordinated (uplink
  active); alone, or with `cluster_mode` ALONE, it runs its own clock. It follows
  even on its own external power. Its own input keeps it ACTIVE for a grace of
  two heartbeat periods so a parent heartbeat sent before the input arrived does
  not put it back to sleep.
- While any member is joined the coordinator goes no deeper than SLEEP: system
  off cannot be woken over the link. OFF applies only when it is alone.
- Not in GET_MEMBERS (log only); battery stays BATTERY_STATE. Heartbeats keep
  their period in SLEEP (a later power pass may stretch them).

### 5.9 Version skew

Ruling Q9:

- **Wire:** caps-gated as today (§0 wire rule); a feature runs only between
  members that both set its bit.
- **Coordinated mode needs the same firmware major** on every member. A member
  with another major runs alone (its uplink is never ready) and does not take
  the coordinator's config (CONFIG_REFUSED, reason major). The major is the one
  in its parent's HELLO cluster tail. GET_MEMBERS shows each member's version,
  and the app derives the skew warning from it (no flag on the wire) and offers
  "update all members".
- **Config:** CONFIG_SYNC and the app send a member only tables its GET_LIMITS
  feature bits accept (§7.8).
- **Updating a cluster:** the app updates followers first, then the coordinator,
  each through the relay when not attached (firmware-update plan D3, §12b), and
  re-reads GET_MEMBERS after each.

### 5.10 Event timing across members

Ruling Q14. Tap-hold, combos and mod-tap that span members depend on the order in
which keys were pressed, not the order in which they arrived (audit #58 fixed
the order within one engine drain only).

- Followers stamp every forwarded input event in **coordinator time**, using the
  offset the node-bus TIME_SYNC step already measures at join
  (`REMAPPR_PKT_TIME_SYNC`, `lib/node_proto/include/remappr/node_proto_msg.h:54`), refreshed
  while the link is up. The stamp is an append-only field behind a caps bit.
- The engine orders queued events by capture time across drains.
- A combo or tap-hold window that spans members gets the link's measured p99
  added to its decision deadline, so a late follower edge is not missed.

Part 8 rulings (2026-11-19):

- The stamp already exists: every INPUT_EVENT record has a 16-bit, 16 µs-tick
  `timestamp` (0 = unstamped), in coordinator (root) time once time sync has
  converged. Mode A stamped it before D3; part 8 stamps mode-B events too. No
  caps bit: bit 18 stays reserved.
- The late slack is a fixed `CONFIG_REMAPPR_CLUSTER_LATE_US` (default 2000 µs, the
  wired budget), not a measured p99, applied to combo and tap-hold deadlines
  only while a member is joined. A measured p99 may replace it later.
- Histograms (§11.1) count capture → arrival at the coordinator per member, the
  latency the link adds; host-submit latency would fold in behavior decisions.
  They are served by NS_CLUSTER `GET_LATENCY` (op 0x08), not a GET_DIAGNOSTICS
  tail (no headroom there).
- No cluster_sim budget check (it runs src/sim, not the keyboard): unit tests and
  the HIL gate. The GPIO / logic-analyzer calibration is owed (no analyzer on the
  bench).

Part 8 HIL findings (2026-11-21, U5A5 coordinator + U575 follower, 1 Mbit USART):

- Two clocks never run at one rate: the bench pair drifts ~400 ppm (the U575 on
  MSI locked to LSE, the U5A5 on HSE), so the offset is a ramp of ~400 µs/s.
  An offset-only EMA (alpha 1/4, 1 s resync) trailed it by 3 resyncs plus up to
  one resync of drift: every stamp read 1.2–1.6 ms old, for a real link of
  ~0.2 ms (follower submit → TX done 154 µs; coordinator RX → handled 24 µs
  median). The sync filter now tracks the rate as well, and `to_root`
  extrapolates it between exchanges (`lib/node_proto/timesync.c`, no wire
  change). 240 samples: all < 1024 µs, 236 < 512 µs (before: 3/240 > 2 ms).
- Ruled out by a per-event ring on both boards: the 1 s TIME_SYNC exchange (no
  outlier within 100 ms of one), the shell injection thread (lowest priority),
  and follower TX scheduling.

---

## 6. Topology matrix

| # | Topology | Coordinator | Mode | Host links carrying input | Fallback | Latency path |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | Wired halves (UART/SPI/I2C), one on USB | the USB half (election) | coordinated, A or B | coordinator's USB | follower alone if wire drops (it has no host link unless on USB/radio/BLE) | member → wire → coordinator → USB, < 2 ms added |
| 2 | Wired halves, **both** on USB | election (transport class tie → UID) | coordinated | coordinator's USB only; follower USB control-only | either half alone on its own USB | as row 1 |
| 3 | ESB or BLE peer link, one half on a host link | the host-linked half | coordinated | coordinator's link | follower alone via its own host link if it has one | member → peer radio → coordinator → host; ESB < 5 ms p99; BLE peer ≥ 7.5 ms, off by default (§8.3) |
| 4 | Both halves on the dongle, no peer link | none (each alone) | alone | each half's pipe; dongle OR-merges | — | each half → dongle → USB, < 5 ms p99 |
| 5 | Both on the dongle **and** a peer link | the elected half | **configurable**: alone via dongle, or coordinated over the dongle | alone: both pipes; coordinated: coordinator's pipe | coordinated → alone when the link drops | coordinated adds a peer hop; ships after measurement (§10 D6) |
| 6 | Heterogeneous: keyboard + trackball / numpad / joystick | the keyboard (higher election score) or configured | coordinated; each function merged by the coordinator | coordinator's link, all functions | each member alone | as rows 1–3 by transport |

Row 5 reuses the dongle's shared keyboard ticks (TDMA slots are per device
class, not per node: `lib/radio_proto/include/remappr/radio_proto.h:363-392`), so two keyboard
halves on one dongle compete for the same keyboard sub-slots. That is fine for
alone mode (each sends only its own changes) and is the reason coordinated-over-
dongle ships only after it is measured.

---

## 7. Control plane and the app/client spec

This section is the exact contract the app and client track implements
(`feat/remappr-firmware-improvements` in the client and app repos). Every
firmware wire change below is mirrored in `tools/control_cli` in the same
firmware PR; the TS changes are listed in that PR's body for the app track.

### 7.1 `NS_CLUSTER` (0x0C)

New RUCP namespace. 0x00–0x0B are taken (`subsys/remappr/control/include/remappr/control.h:444-461`,
SENSOR = 0x0A, HOST = 0x0B), so CLUSTER is **0x0C**. Served by any image with the
cluster runtime; others answer `ERR_CMD` (RUCP §5.1 forward-compat law). It has
a GET_MANIFEST entry with `ns_version = 1`; the client gates on it the way it
gates every namespace since client #132 (`KNOWN_NS_VERSION`).

| Op | Verb | Sealed | Request | Response |
| --- | --- | --- | --- | --- |
| 0x01 | GET_CLUSTER_INFO | no | — | `u64 id, u8 id_source, u8 mode, u8 fwd_mode, u16 coordinator, u8 member_count, u8 my_short_id, u8 my_side`, then append-only `u8 flags` (bit0 id locked, §5.1; bit1 skew: a member runs alone because of its version, §5.9; bit2 side conflict: a half runs the complement of its claimed side, §5.2; bit3 BLE peer: this image's peer link is BLE, so the app labels pairing "≥ 7.5 ms, not for gaming", §8.5), `u8 my_side_source` (§5.2, D7) |
| 0x02 | GET_MEMBERS | no | `u8 start` | paged: `u8 total, u8 count, count × {u16 short_id, u8 uid[8], u8 side, u32 function_bits, u8 link (transport), u8 role, u8 battery_soc, u8 fw_major, u8 fw_minor, u8 fw_patch, u16 position_base}` |
| 0x03 | SET_CLUSTER_ID | **yes** | `u64 id` (0 = clear to minted) | status |
| 0x04 | SET_SIDE | **yes** | `u16 short_id, u8 side` (0xFF = clear to inferred) | status |
| 0x05 | SPLIT | **yes** | `u16 short_id` | status |
| 0x06 | MERGE | — | reserved: an app action (ruling 2026-11-19, below) | ERR_CMD |
| 0x07 | RELAY | per inner frame | `0xE2` frame for a member (§7.3) | the member's `0xE2` reply |
| EVENT | MEMBER_JOINED / MEMBER_LEFT / COORDINATOR_CHANGED | — | — | `u16 short_id, u8 uid_len, uid[]` via SUBSCRIBE_EVENTS (RUCP §7.5) |

Member records are fixed-size (23 bytes; `uid` is the 64-bit node UID, §9.4) so
a page fits the smallest transport chunk: at most 2 records, 48 bytes with the
header, the unsealed chunk. The host pages with `start` until
`start + count == total`. The answering node lists itself first (`link` 0), then
the members it heard: a coordinator every member's HELLO or NODE_DESCRIPTOR, a
follower only itself. `battery_soc` is 0xFF until D3 part 7 fills it.
`position_base` is where the member's keys start in the cluster keymap (§5.3),
0xFFFF when it is not placed or the image places nothing. Events use class bit 1 (`CLUSTER`) of
SUBSCRIBE_EVENTS, event ids 0x01 / 0x02 / 0x03 in the order above; a
COORDINATOR_CHANGED for a remote coordinator carries `uid_len` 0.

**Rulings (2026-11-19, D3 part 3):**

- **SPLIT refuses while wired.** A wire is enough to be in a cluster (Q2), so
  SPLIT answers ERR_STATE while any cluster link is up; with none (dongle-only,
  wireless) the member mints a fresh id.
- **SET_SIDE and SPLIT act on the node they are sent to.** `short_id` must be 0
  or the node's own; another member answers ERR_ARG. The app reaches another
  member by sending the verb to it through CLUSTER.RELAY (§7.3), sealed with that
  member's session, so no node ever changes another.
- **MERGE is an app action, not a device verb** (ruling 2026-11-19, D3 part
  4). A coordinator cannot seal a write for another member (Q13), so the app
  merges by sending SET_CLUSTER_ID to each member itself, through CLUSTER.RELAY
  where it is not attached, each sealed with that member's session. Wired
  members also adopt an app-set id from the coordinator's ROSTER_SYNC (§5.1).
  Op 0x06 stays reserved and answers ERR_CMD.

### 7.2 Stable node UID on the wire

`GET_DEVICE_INFO` stays frozen. The UID and cluster id ride as the
GET_PERSONALITY_MAP tail (§3.4), so the app learns both in the discovery
round-trip it already makes, for direct and relayed nodes alike.

### 7.3 Reaching members: node-bus MEMBER_INFO and `PKT_RUCP_RELAY`

The node plan reserved a "node-bus relay leg" (node plan §7): an app attached to
the coordinator cannot reach a follower's control plane. RUCP §6.2 step 3 already
specifies the bytes: a relay re-injects the `0xE2` frame verbatim as the payload
of a node-bus CONTROL packet, `dst = target_node`, opaque to every hop. This
document implements it:

- **`REMAPPR_PKT_RUCP_RELAY = 0x23`**, the next free node-bus packet type.
  Payload: `u16 target, u16 origin, u8 kind (0 request, 1 reply)`, then the
  `0xE2` frame verbatim (≤ 64 bytes). It is sent **broadcast** with the
  recipient in the payload: node-bus unicast is consumed only on the static
  node-id, not on a follower's granted short-id, and the public send floods
  downstream only (D3 part 4). Every node floods it on; only the named one
  takes it. The member hands it to the same dispatcher USB uses, as transport
  `REMAPPR_DEVICE_RUNTIME_CLUSTER`; each frame of its reply (a FRAG chain is
  several) goes back with `target` = the original `origin`. Advertised by caps
  bit `RUCP_RELAY` (§9.3); a peer without it floods the packet on and never
  answers, so the relay times out.
- **The attached node answers later.** Control dispatch is synchronous on the
  node's run loop, so CLUSTER.RELAY keeps one pending entry (the host request's
  UCH, cmd, seq and reply path), answers with no reply at dispatch time, and
  sends one CLUSTER.RELAY reply per member reply frame when it comes back, or
  ERR_STATE after `REMAPPR_CLUSTER_RELAY_TIMEOUT_MS` (500 ms). A second relay
  while one is outstanding gets ERR_STATE (the client retries).
- **`MEMBER_INFO`**: each member's uid, side, function bits and fw version ride
  its HELLO tail, restated to the coordinator by NODE_DESCRIPTOR, and its
  battery rides BATTERY_STATE (§9.3), so GET_MEMBERS answers from the
  coordinator's roster with no extra round-trip.
- **Directly attached app → member:** the app sends `CLUSTER.RELAY` to the
  attached node with the member's `0xE2` frame (its UCH `target_node` = the
  member's cluster short-id). The attached node forwards it as `PKT_RUCP_RELAY`.
- Auth: the member's session is with the app (RUCP §6.2 step 4). A sealed inner
  frame is opened only by the member; the relay never sees plaintext.
- **What a member accepts over the relay** (ruling Q13, amended 2026-12-16):
  reads in plaintext; a write as on the member's own USB. With its control
  auth on (release images) a write must come sealed with the app's session
  with the member, so a wired peer can read a member but cannot change it.
  With auth off (dev images) a plaintext write is served, as on its USB: the
  relay is no weaker than the cable. The 2026-11-19 strictness (sealed even
  with auth off) is dropped so the app can edit members on dev boards.

### 7.4 Through the dongle: nested `0xE2` frames, dongle unchanged

The dongle assigns RUCP short-ids by **pipe**: `pp->short_id = hub->pair_pipe`
(`lib/dongle_hub/hub_pairing.c:183`, pipes 1..7, `lib/dongle_hub/include/remappr/dongle_hub.h:194`).
Node-bus short-ids are allocated **per cluster** by ROUTE_UPDATE. Both spaces
start at 1, so a single `target_node` cannot address "the follower behind the
half bonded on pipe 3": RUCP §6.2 step 3 assumed one shared address space, and
with a dumb dongle that does not hold.

Fix without touching the dongle:

```
outer:  [0xE2][UCH target_node = pipe short-id of the bonded member, ns = CLUSTER]
        [req: cmd = RELAY | seq | arg_len]
        arg = inner: [0xE2][UCH target_node = cluster short-id of the far member]...
```

The dongle routes the outer frame by pipe exactly as today. The bonded member
peels CLUSTER.RELAY and forwards the inner frame over the cluster link as
`PKT_RUCP_RELAY`. Cost: the outer wrapper takes 13 bytes of the 64-byte radio
CTRL payload (1 tag + 8 UCH + 4 request header), 15 on the reply. The **client**
takes that off the member's own `GET_LIMITS` chunk sizes when it nests a frame
(ruling 2026-11-19): `GET_LIMITS` stays byte-identical
(`REMAPPR_CLUSTER_RELAY_REQ_OVERHEAD` / `_RESP_OVERHEAD` in `cluster_ns.h`).

When members bond to the dongle directly (§5.7), each has its own pipe short-id
and no nesting is needed.

### 7.5 App grouping rules

1. Discover every endpoint the host sees (USB, BLE, and each dongle's
   `LIST_NODES`).
2. For each, read `GET_PERSONALITY_MAP` (direct or relayed); take `cluster_id`
   and `uid` from the tail. No tail → a standalone device (today's behavior).
3. **One row per non-zero cluster id.** Members appear inside the row with
   battery, link, side and firmware version, from `GET_MEMBERS` when a
   coordinator is reachable, else from each member's own replies.
4. A member reachable by two routes (USB and dongle) is one member, keyed by
   uid; the app uses the best route (USB > dongle > BLE). The uid is the app's
   one stable device key (ruling Q10): it replaces the serial-based key of app
   #218 for snapshots, recents and auto-connect, and it is the client's
   `NodeView.deviceId` (client #134) for relayed nodes.
5. This works when the halves connect separately (row 4 of §6): two dongle pipes
   reporting the same cluster id form one row.
6. Cluster id 0 (not in a cluster) → one row per device, as today.

### 7.6 Combined layout

- **Same-image split.** Each half serves the **whole-board** layout from
  `GET_KEY_LAYOUT` (both halves are built from the same JSON). The app reads
  it from any reachable member.
- **Heterogeneous cluster.** Each member serves its own layout; the app composes
  them with each member's `position_base` (from GET_MEMBERS) and writes the
  result as TBL_CLUSTER (table 21, ruling Q3), so the device remembers the
  offsets with no app running. TBL_CLUSTER v2 adds the side map (§5.3) and is
  gated by a feature bit (§7.8).

### 7.7 Client mirror checklist (for the app track)

- `NS_CLUSTER = 0x0C` and the op table above.
- GET_PERSONALITY_MAP tail parse (§3.4), length-gated.
- Nested-frame builder for dongle-relayed members (§7.4).
- Grouping rules (§7.5) and a cluster row UI with members inside.
- `control_cli`: `cluster-info`, `cluster-members`, `cluster-set-id`,
  `cluster-set-side`, `cluster-split`, `cluster-merge`, `--via-member`.
- NS_CLUSTER manifest / `ns_version` gating; the sealed verbs go through the
  client's mutation path (`callMutation`, client #127).
- The uid as `NodeView.deviceId` and as the app's stable key (§7.5).
- The new GET_LIMITS feature bits (§7.8) before writing `cluster_mode`,
  `cluster_power` or TBL_CLUSTER v2.
- The per-member version and the skew flag (§5.9); "update all members".
- The latency histograms in GET_DIAGNOSTICS (§11.1).
- "Pair halves" (§5.6) and the BLE-peer opt-in with its latency label (§8.3).

### 7.8 Blob gating

Every blob change in this plan follows the audit's rule (#181): a host writes a
table or a table version only to a device that sets its GET_LIMITS feature bit
(`subsys/remappr/control/include/remappr/control.h`; bits 0–20 are taken, 13–20 by the behavior
families). New bits:

| Bit | Name | Gates |
| --- | --- | --- |
| 21 | CLUSTER_MODE | `cluster_mode` byte in TBL_PERSONALITY (§5.4) |
| 22 | CLUSTER_POWER | `cluster_power` byte in TBL_PERSONALITY (§5.8) |
| 23 | TBL_CLUSTER_V2 | TBL_CLUSTER v2 with the side map (§5.3, §7.6) |
| 24 | MACRO_CALL | a TBL_MACRO CALL step (behavior redesign phase 6) |
| 25 | ANY_PERSONALITY | a config that declares another node personality than the device's (§3.4) |

Each bit is set only by an image that applies the field, as for bits 6–11.

---

## 8. Cluster link transports

### 8.1 `remappr_clink_ops`

The node-bus byte pipe sits behind one vtable
(`subsys/remappr/node_bus/node_bus_internal.h`); the UART transport, in an
async and an IRQ variant, is `node_bus_uart.c`. A backend feeds `rx_rb` and
clears `tx_busy` once the frame in flight has left:

```c
struct remappr_clink_ops {
    int  (*tx_start)(struct nb_port *p, size_t len);
    int  (*rx_start)(struct nb_port *p);
    void (*rx_stop)(struct nb_port *p);
    int  (*rate_get)(struct nb_port *p, uint32_t *rate);   /* §8 baud switch */
    int  (*reconfigure)(struct nb_port *p, uint32_t rate); /* NULL without it */
};
```

`struct nb_port` holds the ops plus the bus device. COBS/CRC framing, the join
FSM, election, ROUTE_UPDATE and CONFIG_SYNC are unchanged above it.

### 8.2 `remappr,cluster-port` binding

`remappr,node-bus-port` fixes `direction` in devicetree
(`dts/bindings/remappr,node-bus-port.yaml:36-45`: `downstream` default or
`upstream`). Two halves running the same image cannot both be downstream. The new
binding:

```yaml
compatible: "remappr,cluster-port"
properties:
  transport: { type: string, enum: [uart, spi, i2c, esb-peer, ble-peer] }
  bus:       { type: phandle }        # the UART/SPI/I2C device; absent for radio
  direction: { type: string, enum: [auto, downstream, upstream], default: auto }
  detect-gpios: { type: phandle-array }
  attention-gpios: { type: phandle-array }   # SPI/I2C: target raises it to be polled
  side-gpios: { type: phandle-array }        # the strap (§5.2), optional
```

`direction: auto` lets election decide; the port reconfigures after the election
result (the observer list, §2.5). `remappr,node-bus-port` stays as an alias that
maps to `transport = uart` with a fixed direction, so existing boards build
unchanged.

Built so far (D4 parts 1–2): `transport: uart` only, no `attention-gpios` yet;
`direction` defaults to `auto`. An auto port faces the members while the node
is the coordinator and the coordinator otherwise, and turns (the link departs
and rejoins) when the role changes. The role is the elected one with
`CONFIG_REMAPPR_NODE_BUS_ELECTION`; without it, the configured role (the
Kconfig MAIN pin or the config-blob role), never a §N5a degrade, so a follower
whose coordinator went silent keeps facing it. For now an auto port must be the
node's only port (two-member clusters); a relay needs a rule for which port
faces the coordinator (the one the winning beacon arrives on) and keeps fixed
directions until then. Later parts add `spi` and `attention-gpios` (part 3)
and `i2c` (part 4).

**SPI (part 3) is parked.** A first SPI transport was written (local branch
`feat/d4-spi`, 2026-11-22) but never tested on hardware and never merged; dev has
since reworked the link vtable and the port binding for the ESB and BLE peers.
When SPI is picked up again, write it from the beginning against the current
vtable and binding instead of rebasing that branch, and prove it on the bench
(two boards wired over SPI) before it merges. I2C (part 4) waits for it.

### 8.3 Transports, in build order

| # | Transport | Notes |
| --- | --- | --- |
| 1 | UART/USART | Today's node-bus, behind the vtable. HW-proven. |
| 2 | SPI | **Parked:** to be rewritten from scratch and bench-tested (see §8.2). Controller role from side or strap (the left half drives by default); target raises `attention-gpios` when it has a frame. |
| 3 | I2C | As SPI; controller polls on attention; lower rate, suits numpads and small members. |
| 4 | ESB peer | Half ↔ half 2.4 GHz. **No dongle:** the host-linked half acts as a mini-hub for the other (it runs the hub pairing and a keyboard slot). **With a dongle:** both halves share the dongle's keyboard ticks (§6 row 5). Encrypted and bonded like a dongle link: the same `lib/radio_crypto` session, including the counter resync across lost frames (#179). |
| 5 | BLE peer | nRF: multi-role (peripheral to the host, central or peripheral to the other half). STM32 + coprocessor: only via `hci_spi`, which excludes ESB on that coprocessor (`snippets/remappr-radio-spi/snippet.yml:8-9`: the coprocessor runs one personality at a time). Ruling Q4: built after the ESB peer, **off by default** (`CONFIG_REMAPPR_CLUSTER_BLE_PEER`), and the app enables it per cluster with a "≥ 7.5 ms, not for gaming" label. It has its own budget (§11.1) instead of the < 5 ms radio one. Design: §8.5. |

The radio PHY seam stays chip-agnostic (§12b): ESB peer goes through
`subsys/remappr/wireless/include/remappr/radio_phy.h`, not nrfx directly.

### 8.4 ESB peer (D6)

Ruled 2026-12-02. Scope: §6 row 3 only (one half on a host link, the other over
ESB), single-chip nRF52840 halves. Not in D6: the STM32 + coprocessor tier (its
SPI link has no byte pipe, only the 64 B relay verbs), coordinated-over-dongle
(row 5 keeps each half alone on the dongle, as today; measured later), and the
BLE peer (§8.5, ruled 2026-12-09).

**What exists.** Both ESB roles are separate files over the one ESB driver:
`subsys/remappr/wireless/nordic/phy_esb_dev.c` (device, PTX) and `phy_esb_hub.c`
(hub, PRX). Nothing forbids both in one image, but nothing arbitrates the driver
between them or switches roles at runtime. `lib/dongle_hub` (hub state, pairing,
session) is plain C; the dongle app owns its scheduling, beacon window, downlink
queues and bond storage. `tools/ci/symbol_rules.txt` forbids `DONGLE_HUB`
outside the dongle images.

**Build.** `CONFIG_REMAPPR_CLUSTER_ESB_PEER` (a preset's choice, default n)
builds both ESB roles, the hub library and the peer glue
(`subsys/remappr/cluster/peer_esb/`). The symbol rule allows `DONGLE_HUB` in
images with it. Only the preset scenario builds it, with its own size budget.

**Port.** `remappr,cluster-port` with `transport = "esb-peer"`, no `bus`,
`direction = auto`: the coordinator (the elected half, §2.5) runs the hub role,
the follower the device role. A role change turns the port as an auto UART port
does (the link departs and rejoins), and the radio re-inits in the other role
through one owner of the ESB driver (`remappr_phy_esb_set_role()`).

**Data path (hybrid).**

- *Inputs* go as the native radio input packets (KBD_STATE, KBD_EXT, CONSUMER,
  SYSTEM, MOUSE) in the member's 1 kHz slot, the path proven to the dongle: full
  state, so a lost packet is repaired by the next, with a 4 B MIC. On the peer
  link only, each one carries a trailing `u16` capture age in µs (the time from
  capture to TX). The dongle never sees a peer packet (another address and
  bond), so its decoder is unchanged. The coordinator diffs each member's state
  into the per-source merge the node bus feeds in mode B (`cluster_coord.c`, §9.1).
- *Node-bus control* (HELLO, NODE_INFO, HEARTBEAT, MEMBER_INFO, CONFIG_SYNC,
  ROUTE_UPDATE, RUCP relay) rides CTRL as a byte pipe behind
  `remappr_clink_ops`: the COBS stream is cut into CTRL payloads tagged `0xE3`
  in byte 0 (`0xE2` stays the RUCP relay tag), and the receiver appends them to
  `rx_rb`. Join, election and config sync above it are unchanged.
- *Uplink*: the member's CTRL goes in its slot, one in flight, as to a dongle.
  *Downlink*: the coordinator serves one member, so it opens its TX window at
  tick 0 of every 8 ms period (the dongle does once per 32 ms dwell): the beacon
  plus queued CTRL, unicast with HW-ACK.

**Pairing.** NS_CLUSTER `0x09 PEER_PAIR` (sealed; `u8 seconds`, 0 = close)
opens the pairing window on the coordinator and puts the follower in pair mode.
A device button reaches the same action through `TBL_ACTION_BINDING`, not a
hardcoded pin. The handshake is the dongle's (X25519 + HKDF, trust on first
use). Both halves store the whole bond (both sides' keys and the pipe address,
settings key `remappr/peer/bond`), so the halves can swap roles without pairing
again. One bonded peer per port. Mirrored in `control_cli` and `protocol.ts`.

**Dongle link.** A half uses its peer link or its own dongle link at a time,
never both. In D6 a peer image does not pair with a dongle; a follower whose
peer is gone runs alone on its own host link if it has one.

**Time base.** The coordinator's beacon carries `epoch_us` every period. The
member feeds that offset and its rate into the cluster time base (`to_root`,
§5.10), so a capture stamp is coordinator time without a TIME_SYNC exchange on
this port. The coordinator records capture → arrival per member (link
`esb-peer`) in the `GET_LATENCY` histogram; the HIL gate is p99 < 5 ms.

**Built (D6 part 3, rulings 2026-12-06).** `subsys/remappr/node_bus/
node_bus_esb.c` (`nb_esb_ops`) is the `esb-peer` backend; the binding takes
`transport = "esb-peer"` with no `bus`, and the port must be `direction: auto`.

- *Chunks*: byte 0 `0xE3`, then up to 63 COBS stream bytes, no sequence
  number. The first chunk of a frame starts with a `0x00` delimiter, so a frame
  cut short by a lost chunk ends there; the frame CRC drops it and the node bus
  repeats what must arrive. The follower's chunks go up its device link's CTRL
  FIFO; the coordinator's wait in a 12-chunk queue and are sealed into the
  mini-hub's downlink (4 per window) when a window has room.
- *Full duplex*: the device link used to retire a staged CTRL uplink whenever a
  CTRL downlink arrived (the relay's request → reply rule). Only a `0xE2`
  request does that now; dongle images receive nothing else, so they are
  unchanged.
- *Presence*: the port's peer is present while the radio link is: the device
  link LINKED, or the member's session up and heard within 1.5 s on the
  mini-hub. Join starts at link-up; a link loss is a departure at once.
- *Radio role*: a follower runs the device role, a coordinator the hub. Two
  halves that both won an election alone (both on a host) would both be hubs
  and never hear each other, so a coordinator that paired as the member (the
  bond's member id is its own) alternates device and hub every
  `CONFIG_REMAPPR_CLUSTER_ESB_PEER_YIELD_MS` (2 s) while unlinked, device
  first. Linked, a half keeps the role that linked; the election over the link
  then decides and both radios follow the turned port.

**Built (D6 part 4a, rulings 2026-12-06).** The device link no longer holds
input behind CTRL on a peer image (`remappr_link_config.input_first`, built
only with `CONFIG_REMAPPR_RADIO_LINK_INPUT_FIRST`, which `CLUSTER_ESB_PEER`
turns on). On a dongle link a staged §6 reply still
goes out whole before input, so the ACK that retires it is its own. On the peer
link input takes the owner slot when due, and while input and node-bus chunks
both wait they take turns, so a `CONFIG_SYNC` burst does not stall typing and
1 kHz mouse motion does not starve the pipe. An ACK retires a chunk only when
that pass sent it; a chunk that got no verdict is re-sent at the retry cadence.

**Built (D6 part 4b, rulings 2026-12-06).** Member input rides the native
radio input packets.

- *Wire*: with `CONFIG_REMAPPR_RADIO_PEER_AGE` (on with `CLUSTER_ESB_PEER`)
  KBD_STATE, KBD_EXT, MOUSE, CONSUMER and SYSTEM end with a `u16` LE capture
  age, µs from the input's hand-over to the radio until its TX, saturated at
  `UINT16_MAX`. Both halves of a peer link build it, so both ends agree; dongle
  images do not, and their wire is unchanged. A queued keyboard state keeps
  its own hand-over time; a mouse frame counts from its oldest motion.
- *Follower*: the cluster uplink stays the coordinated sink. On a peer image
  its ops are the radio input calls (full state), not the node-bus forwarder,
  so a follower that also has USB still types through the coordinator. The
  radio is no host sink there: alone, a follower types only on its own host
  link.
- *Coordinator*: the mini-hub's input callback (`peer_input.c`) diffs each
  packet against what it took before and emits the events a member's node bus
  carries in mode B: KEY usages (modifiers as `0xE0`..`0xE7`), CONSUMER and
  SYSCTRL full state, MOTION and SCROLL records, then POINTER button edges.
  Each is stamped in cluster time from the age and queued to the node-bus
  thread (`remappr_node_bus_esb_input`), which takes it in as if read off the
  `esb-peer` port with the member's short id: the merge, the held-key release
  on departure and the `GET_LATENCY` histogram are the ones every member uses.
  A new or rejoined member starts from nothing, so what it holds is pressed
  again.

**Built (D6 part 5, rulings 2026-12-06).** The follower's cluster clock comes
from the beacon.

- *Epoch*: the mini-hub's beacon carries its node-bus clock
  (`remappr_node_bus_ts_now()`, the clock the time-sync exchange stamps), and
  its windows sit on whole periods of that clock, because a member places its
  slots by `epoch % period`. 2^32 µs is no multiple of a period, so the period
  that ends at the u32 wrap (every ~71.6 min) is short; both ends read the same
  epoch and stay in step.
- *Follower*: the device link keeps the last beacon's epoch and its arrival on
  the follower's node-bus clock (`remappr_radio_beacon_time()`). On the
  `esb-peer` port a SYNC_RESP folds the offset from that beacon (no older than
  100 ms), not from its own four stamps: the 8 ms downlink window skews the
  exchange by up to ±4 ms. The exchange still runs at the resync cadence, for
  the parent's root offset only, so a hub that is not the root still chains
  right. The epoch is stamped before the hub's TX and the arrival after the air,
  so the follower's clock reads a fixed ~0.1–0.3 ms behind; HIL measures it.
- *Latency*: the coordinator stamps peer input itself (part 4b), so the
  `GET_LATENCY` histogram counts capture → merge for a peer member as for any
  other. A member that joined on an `esb-peer` port reports link
  `REMAPPR_CLUSTER_LINK_ESB_PEER` (2) in `GET_MEMBERS` and `GET_LATENCY`;
  mirrored in `control_cli` and `protocol.ts`.

**Built (D6 part 6, rulings 2026-12-06).** Two scenarios build the peer images,
each with its own size budget:

- `app.remappr.keyboard.nrf52840dk.esb_peer`: the HIL image, the same on both
  DKs; with `election_keyboard.conf` either one may coordinate.
- `app.remappr.mouse.nrf52840dk.esb_peer`: a mouse member over the peer link,
  so CI also compiles the radio mouse uplink.

The `remappr-esb-peer` snippet (node bus + `CLUSTER_ESB_PEER`; was `esb_peer.conf`) goes on top of the
`remappr-radio-local` snippet; the port is a bench overlay
(`tests/rigs/peer/esb.overlay`), and board-gen learns the
`esb-peer` port with real hardware. A node-bus keyboard holds a 16 KiB config,
so the DK's config slots grew to 16 KiB each. Against the radio keyboard the
peer keyboard costs ~45 KB flash and ~26 KB RAM: the 16 KiB config buffer
(+8 KB), config-sync reassembly (4 KB), the node-bus ports and thread, and the
mini-hub's thread and queues.

**HIL fixes (D6 part 7, 2026-12-07).** The first run on the two DKs found:

- *Mini-hub stack*: 2048 B overflowed on the first pairing (the hub's side of
  the handshake peaked at 2300 B). It is
  `CONFIG_REMAPPR_CLUSTER_ESB_PEER_HUB_STACK`, default 4096.
- *Control on a DK half*: the keyboard peer scenario adds the control
  HID, so the app reaches a DK half directly for `PEER_PAIR` and
  `GET_LATENCY` (since boards plan step 8 every DK keyboard has it, from
  `app_keyboard.overlay`).
- *USB core for control alone*: a keyboard whose devicetree has `hid_ctrl`
  now brings up `REMAPPR_USBD` itself; before, the control interface's
  default skipped its own dependency and a keyboard without `hid_kbd` failed
  to build.

**Pairing and the radio role before an election (D6 HIL, ruling 2026-12-07).**
The election only campaigns once a port's link is present, and the peer link
needs a hub: two halves that no config or pin made the coordinator both ran
the device role and never heard each other.

- *Pairing*: `PEER_PAIR` on a half that runs the hub, or has a host link of
  its own (USB, BLE; not the cluster uplink), takes the hub role and opens the
  pairing window; the esb-peer port keeps the radio in the hub role until the
  window ends. Any other half pairs as the device.
- *Before the first link*: the half that holds the hub side of the bond runs
  the hub while unlinked, until its first link since boot; the member runs
  the device role. So the halves find each other with no coordinator.
- *Linked*: a follower keeps its radio role until it joined a coordinator
  over the link, then runs the device role; the election decides, and a
  coordinator that paired as the member keeps its role until it granted a
  short-id to a member whose heartbeat says it follows, then turns to the
  hub; that comes before the member's own join ends, so the coordinator
  turns first, and the member, a hub that hears no frame for 100 ms, turns
  to the device (the roster horizon stays the presence test). Unlinked, the
  member coordinator alternates starting from the role it ran when the link
  dropped (the device from boot), so a pair that just swapped relinks at
  once. The first version kept a linked coordinator's role for good: after a
  failover both halves ran the device and the old coordinator won again (8d
  HIL). With the fix the old coordinator rejoins as the follower 0.2–4 s
  after it returns, set by where it lands in the 2 s alternation.
- *Election tie-break*: on a cluster image the election's UID is the
  chip-derived UID the HELLO carries, not the node-id: two halves flashed with
  one image share node-id 0 and could not break their tie. The score stays
  static (config role, Kconfig); a coordinator moves by failover, not by
  moving the USB cable (ruling 2026-12-07). The beacon's root is a 16-bit fold
  of that UID as well: with node-id 0 on both, a follower took the
  coordinator's beacon for its own echo and re-ran the election every few
  beats (8d HIL).

**ACK-payload link (D6 part 8, rulings 2026-12-07).** The first HIL run (part
7) missed the p99 < 5 ms gate: p50 < 1 ms but 7–10% of edges took 4–16 ms.
Every switch between transmit and receive re-inits ESB (~370 µs), on both
ends: the mini-hub's window cost ~1.1 ms empty and up to 8 ms with
downlink retransmits, the follower flipped twice per uplink, and ~14% of its
uplinks went unACKed whatever the window's place. The follower only caught a
downlink on ESB's retransmits. So the peer link stops switching:

- *Air*: the hub stays in receive (PRX) and the follower in transmit (PTX).
  Every follower frame is sent with ACK and ESB auto-retransmit; everything
  the hub sends rides an ACK. No beacons, no TX window, no TDMA slots on the
  peer link. The dongle's link and images are unchanged.
- *Follower core*: a new pure `lib/peer_link`, built only on peer images
  behind the same `remappr_radio_*` calls the cluster uplink and the
  `esb-peer` port use; `lib/radio_link` stays the dongle's. It sends input the
  moment it changes (the part 4b packets with their capture age), node-bus
  chunks (`0xE3`) as they come, and otherwise a `POLL` every keepalive (40 ms).
  An ACK whose container says *more* makes it poll again at once until the
  hub's queue is empty.
- *Hub*: `lib/dongle_hub` keeps pairing, sessions, MIC and the roster; only
  its beacon and window scheduling go. Its downlinks (pairing replies, sealed
  CTRL) queue per pipe and go out as ACK payloads, one at a time. ESB keeps a
  pipe's ACK payload until a new (not retransmitted) frame arrives on it, so a
  new frame from the follower is the proof the last one arrived: only then is
  it dequeued. `remappr_hub_tick` still runs on a timer for the roster and
  session housekeeping.
- *ACK container*: byte 0 is flags (*more*, *echo*); with *echo*, 8 bytes of
  time follow (below), and no frame; otherwise the hub's next frame follows.
  A CTRL frame is 82 B on air (the ESB cap), so on the peer link a node-bus
  chunk carries 62 stream bytes, not 63, leaving the flags byte room.
- *Time base*: a `POLL` carries the follower's send time (its node-bus
  clock). The hub's next container echoes it with the hub's receive time, so
  the follower gets an offset sample whose only error is the air time; it
  goes into the part 5 filter in place of the beacon epoch, and the TIME_SYNC
  exchange still carries the parent's root offset. The hub's pre-loaded ACK
  could not carry a fresh stamp of its own, hence the echo.
- *Channels*: both halves take the list from the radio channel seed; the
  bond's pipe address picks where they start. The hub stays on its channel
  and steps to the next only after ~1 s without a frame; a follower that
  stops getting ACKs sweeps the list fast and finds the hub within one dwell.
  Moving away from a noisy channel on purpose (the hub saying so in a
  container) comes later.
- *Pairing*: on the first channel of the list. The hub's window listens on
  the pairing pipe as well; the follower sends `PAIR_REQ`, then polls the
  pairing pipe for `PAIR_RESP`, sends `PAIR_CONFIRM`, polls for `DONE`
  (`lib/dongle_hub`'s exchange, its replies as ACK payloads). Then both move
  to the bond's channel.
- *Presence*: the hub's member is linked while it was heard within the roster
  horizon (1.5 s), as now; the follower's link is up while ACKs arrive and
  down after `beacon loss` (600 ms) without one, when it starts sweeping.
- *Goes away on peer images*: the mini-hub's per-period window and beacons
  (part 2a), the beacon-epoch time base (part 5, the window grid included),
  and the device link's input/CTRL turn-taking (part 4a; the follower core
  sends both as they come). The pairing and radio-role rules (#261), the
  node-bus pipe (part 3), the input packets and the coordinator's diff (part
  4b) and the bond stay.

**Built (D6 part 8a, rulings 2026-12-07).** The PHY has both modes on peer
images only (hidden `REMAPPR_RADIO_PHY_ACK_LINK`, selected by the peer
link), as extra ops of the two vtables in `radio_phy.h`. The device's
`ptx_init()` makes `tx()` transmit-only: every frame, pairing pipe included,
goes out with ACK and ESB's 3 × 600 µs retransmits, an ACK payload reaches
the receive callback before `tx()` returns, and the return is the attempt
count or `-EIO`. On `-EIO` the frame is dropped but its packet id is rewound,
so the same bytes sent again are a retransmit to the hub (which repeats its
ACK payload) and different bytes are a new frame; the follower core resends
the same frame, or the hub would count an unheard payload as delivered. The
hub's `ack_put()` arms one payload at a time on any pipe: ESB's "delivered"
event carries no pipe and merges with others, so one armed payload is the
only one it can mean. `ack_drop()` flushes it and keeps that pipe closed
until its next new frame (ESB would drop the next payload there unsent);
`ack_listen()` retunes with the payload kept. The mock models the same ESB
rules (packet id, retransmit, delivery on the next new frame) with loss
injection for part 8b's tests.

**Built (D6 part 8b, rulings 2026-12-07).** `lib/peer_link`
(`lib/peer_link/include/remappr/peer_link.h`, `REMAPPR_PEER_LINK`, on with the peer link) is
the link's pure core; nothing calls it until part 8c wires both ends.

- *Follower* (`remappr_plink_*`): `lib/radio_link`'s shape, action bits and an
  out struct; the glue runs the PHY `tx()` and hands back its verdict and the
  ACK payload. One frame is in flight, and one that went unACKed goes again
  byte for byte. Each full-state report (keyboard, KBD_EXT, consumer, system)
  queues 8 states with their hand-over times, mouse motion with the same
  buttons is summed, and the oldest input goes first; then a `POLL` when 40 ms
  have passed since the last one, then node-bus chunks. The stored bond is
  `lib/radio_link`'s, so a bond survives the switch.
- *POLL*: report `0x0D` (peer images only), the follower's send time, input
  MIC. A sample counts only when that POLL went through on its first attempt;
  it is `{hub time, send time + air time}` for the part 5 filter.
- *Nudges*: the hub holds one ACK payload until the follower's next frame
  proves it arrived and fills the slot again only after that frame, so an echo
  armed after a POLL would hold every downlink back a whole keepalive. The
  follower sends a two-byte empty PAIR frame (no echo) after a POLL until its
  echo comes, once after any container, and for *more*: three small frames per
  keepalive, and the slot is free between them.
- *Session*: a sweep keeps it (the counters never drift, the resends are the
  same bytes). The container's third flag, *resume*, says the hub has no
  session for the pipe (it restarted, or tore it down): only then the follower
  runs the two-packet resume. The flag is plain, like the beacon was; a forged
  one costs a resume.
- *Channels*: the seed list; both ends start at the sum of the bond's base
  address modulo its length (the same on every pipe of a hub), pairing on the
  first. Loss (600 ms without an ACK) drops the frame in flight and any mouse
  motion, then sweeps a channel per frame for 1.5 s, then a pass a second; the
  relink sends every full state in use again.
- *Hub* (`remappr_plink_hub_*`, beside `lib/dongle_hub`): one queue for all
  pipes (12 frames, CTRL frames up to 81 B so the flags byte fits), the
  latest echo and the resume flag per pipe; a pipe's frames go before its echo
  (every POLL renews the echo). An armed payload whose pipe is silent for
  100 ms (20 ms on the pairing pipe, whose pairer left once it got DONE) yields
  to a pipe with work; that pipe stays closed until it is heard. A session
  reply first flushes what the old session left for the pipe.
  `lib/dongle_hub` opens the POLL and hands its time to the glue.

**Built (D6 part 8c, rulings 2026-12-07).** Both ends run the ACK-payload
link.

- *Follower*: `subsys/remappr/radio_link/radio_link_peer.c` gives the
  `remappr_radio_*` calls over `lib/peer_link`; a peer image builds it instead
  of `radio_link.c` and carries no `lib/radio_link`. The core runs on the
  node-bus clock, so a POLL's send time and each sample are already in the
  time-sync clock; a sample reaches `node_bus_esb.c` through
  `remappr_radio_beacon_time()`, its freshness check unchanged. The bond is the
  shared peer record. No gamepad, ROLE or BATTERY reports (the node bus carries
  member state), and no power sleep: suspend is only the role switch.
- *Hub*: the mini-hub has no windows, beacons or downlink queue. The radio
  stays in receive on the seed channel its base address picks (the follower's
  start), on the first channel while the pairing window and its DONE replay
  run (a linked member keeps that channel after), and moves on after 1 s
  without a frame. Each frame's arrival is stamped in the radio callback on
  the node-bus clock (a POLL's echo carries it); the delivered callback is
  queued ahead of the frame that proved it. Replies, sealed CTRL and echoes go
  through the `lib/peer_link` hub queue, one ACK payload at a time.
- *Node bus*: an `esb-peer` chunk carries 62 stream bytes, so a sealed chunk
  fits an ACK payload beside the container's flags.
- *Part 8c-2*: what peer images no longer build is gone from `lib/radio_link`
  and `radio_link.c`: the part 4a turn-taking (`REMAPPR_RADIO_LINK_INPUT_FIRST`)
  and its tests, the part 4b capture age there (the wire's age stays in
  `radio_proto`, `dongle_hub` and `lib/peer_link`), the part 5 beacon hook and
  the device-role suspend. Dongle images are unchanged.

### 8.5 BLE peer (D6)

Ruled 2026-12-09: all eight recommendations taken. Scope: §6 row 3 for a
cluster whose coordinator reaches the host over BLE, single-chip nRF52840
halves. Ruling Q4 of §13 still holds: off by default, the app shows "≥ 7.5 ms,
not for gaming" before a user turns it on, and its latency is reported, not
gated (§11.1).

**Why not the ESB peer.** No image builds BLE and ESB together. The ESB
driver drives the radio itself, outside the BLE controller's scheduler, so a
coordinator that keeps a BLE host connection cannot also run the ESB mini-hub.
Running ESB in time slots borrowed from the controller would keep ESB's
latency, but it is our own radio scheduling against the host's connection
events, so it was not taken.

**What exists.** `subsys/remappr/ble/` is peripheral only: HID over GATT
through the NCS `BT_HIDS` service, the profile slots (one identity and bond per
host slot, 5 by default) and the control service (`ble_control.c`, ATT MTU 247).
The `remappr-ble` snippet allows 2 connections. HID over BLE is proven on the
nRF52840 DK.

**Rulings.**

1. *Purpose.* The coordinator stays a peripheral to its host and is also the
   central of a second connection to the follower (multi-role on one
   controller).
2. *Roles.* Amended 2026-12-09 (HIL F8, option 1): the link keeps the
   central and peripheral roles it formed with, and either half may
   coordinate over either role; the election (§2.5) does not move them. Both
   halves keep the bond and LE Secure Connections uses its key in either role,
   so a reconnect the other way round needs no new pairing. (As first ruled
   the coordinator had to be the central and a swap reconnected the link
   reversed; each swap dropped the link, both halves elected themselves while
   apart, and they traded the coordinator for up to 10 s.)
3. *Transport.* One custom GATT service on the follower: the follower sends to
   the coordinator by notification, the coordinator to the follower by write
   without response. It is a cluster-link backend, `ble-peer`, carrying the
   node-bus byte stream (§8.1). Inputs are the ordinary node-bus SUBMIT edges:
   BLE already acknowledges and orders every packet, so no native radio
   packets. Not an L2CAP channel.
4. *Pairing.* The ESB peer's controls: NS_CLUSTER `0x09 PEER_PAIR`, `&peerpair`
   and a bound button, and the same pairing window. LE Secure Connections, Just
   Works, bonded. The follower advertises the peer service UUID and its cluster
   id (§5.1), and the coordinator connects only to its own half.
5. *Identity.* The peer link has its own identity, so host bonds and host
   switching do not change. The connection limit goes from 2 to 3. Amended
   2026-12-09 (part 1): a Zephyr central always connects as identity 0
   (`hci_core.c`, only an advertiser picks its identity), so on a BLE peer
   image identity 0 is the peer link on both halves and host profile slot *i*
   is identity *i* + 1. Other images keep slot *i* = identity *i*.
6. *Chips.* Single-chip nRF52840 only. The STM32 + coprocessor tier (`hci_spi`)
   is built but not run until an nRF54L15 controller is on the bench.
7. *Exclusive at build.* A preset builds the ESB peer or the BLE peer, never
   both. A BLE peer image has no ESB, so no dongle link.
8. *HIL.* Two nRF52840 DKs, the coordinator paired to the bench PC over BLE.
   Pass: join, 1000 of 1000 key edges, recovery from a lost link, a role swap;
   p50 and p99 reported. The coordinator runs a keymap that sends nothing,
   with the host's input device grabbed as in the D7 HIL, and it is paired to
   the PC only on the user's go.

**Build.** A Kconfig choice, *peer cluster link*: none (default), ESB peer
(`CONFIG_REMAPPR_CLUSTER_ESB_PEER`, unchanged) or BLE peer
(`CONFIG_REMAPPR_CLUSTER_BLE_PEER`). The BLE peer depends on `BT` and not on
`REMAPPR_RADIO_LOCAL` (no ESB in the image); it selects `BT_CENTRAL`,
`BT_OBSERVER` and `BT_GATT_CLIENT`. The glue lives in
`subsys/remappr/cluster/peer_ble/`. A symbol rule keeps the central and
scanner calls to images with the BLE peer. The host HID service stays
optional: a USB coordinator can run the BLE peer too.

*Built (part 1).* The choice and the symbol. `BT_ID_MAX`, `BT_MAX_PAIRED`
and `BT_MAX_CONN` moved from the `remappr-ble` snippet into
`subsys/remappr/ble/Kconfig` (5, 5, 2; 6, 6, 3 with the BLE peer), and
`ble.c` asserts they fit the profile slots. `ble.c` maps slot *i* to
identity *i* + 1 on a BLE peer image and leaves the peer connection
(identity 0) to the peer glue: it is never a host slot, a stray, or a bond to
reconcile.

**Port.** `remappr,cluster-port` with `transport = "ble-peer"`, no `bus`,
`direction = auto`, as the ESB peer. The port is present while the connection
is up, encrypted, and the central has subscribed to the peripheral's
notifications.

**Connection** (part 2 sub-rulings, 2026-12-09, all recommendations taken).

- *No filter accept list.* Zephyr has one, and host advertising clears and
  refills it, so the peer link filters in software: the central scans
  every advert and connects only to the bonded peer's identity address (no
  privacy, so the address is fixed) or, in the pairing window, to the peer
  service UUID with this cluster's id or none. The peripheral advertises to
  anyone and drops a connection from anyone but its bonded peer outside the
  window. Host advertising keeps the list as before.
- *Its own advertising set.* The peer advert runs on an extended-advertising
  set (`BT_EXT_ADV`, two sets) beside the host's legacy advert, so an unlinked
  half can advertise for its host and its peer at once.
- *Pairing window.* Every half advertises the peer service UUID and its
  64-bit cluster id as service data (26 B, one legacy advert). The half with
  its own host link also scans and connects, so it is the central (the ESB
  peer's rule). Two halves both on a host both scan; if two links form, the
  one whose central has the lower address stays. The cluster ids then merge
  over the link (§5.1).
- *Unlinked.* Both halves record the role of their last link, and a bonded
  half runs that role all the time: the central scans, the
  peripheral advertises. With no record the half with a host link scans.
  Every second period of `CONFIG_REMAPPR_CLUSTER_BLE_PEER_YIELD_MS` (3 s)
  plus a skew of up to half that, taken from the half's identity address,
  the other role joins in, for two halves that recorded the same role. Until
  2026-12-22 the two roles took turns; a half that rebooted could then miss
  the other one for more than 11 s.
- *No role swap.* Once linked the link stays, whichever half the election
  makes coordinator; only a new pairing window drops it. The pipe runs both
  ways in either role: the peripheral notifies on UP, the central writes DOWN.
- *Parameters.* Peer link: 7.5 ms interval, no peripheral latency, 500 ms
  supervision timeout. Scanning is continuous in the pairing window and
  30 ms in every 60 ms when reconnecting. The host link keeps its own
  (7.5–15 ms, latency 30), and the controller serves it first.
- *Start and pairing entry.* The peer glue starts once Bluetooth is up:
  after `remappr_ble_init` on an image with a BLE host link, else it calls
  `bt_enable` itself. PEER_PAIR, `&peerpair` and a bound button reach one
  transport-neutral `remappr_peer_pair(seconds)` that the ESB and BLE glue
  each implement; the window setting becomes
  `CONFIG_REMAPPR_CLUSTER_PEER_PAIR_S`.

*Built (part 2a).* The decision core, `lib/peer_ble` (`lib/peer_ble/include/remappr/peer_ble.h`,
`CONFIG_REMAPPR_PEER_BLE`, selected by the BLE peer): pure C, no Bluetooth
calls. Events go in (window, link up and down, election, host link) and a plan
comes out: the advert (off, pairable, bonded), the scan (off, pairing,
reconnect), whether to drop the link, and whether the recorded role changed.
It also holds both connection filters and the duplicate-link rule.
`tests/peer_ble` covers each rule. Part 2b is the Bluetooth glue that applies
the plan.

*Built (part 2b).* The glue, `subsys/remappr/cluster/peer_ble/peer_ble.c`,
applies the core's plan from one work item (every 100 ms and on each event).
The peer advert is an extended-advertising set on identity 0 with legacy PDUs;
scanning is passive; a matching advert is handed to the work item, which
stops the scan and connects (Zephyr does not scan while it initiates). The
central asks for encryption (`BT_SECURITY_L2`, LE Secure Connections, Just
Works); a new bond on identity 0 forgets any other. The last link's role is
stored under `remappr/peer/ble`. The connection callbacks ignore host links
(identity 1 and up). `ble.c` starts it at the end of its init; an image with
no BLE host link enables Bluetooth itself at boot. Bluetooth sizing lives in
`subsys/remappr/ble/Kconfig`: with the BLE peer, one more connection, two
advertising sets, and the controller's peripheral count set to all but one
connection (with both roles built, the SoftDevice controller would otherwise
allow one peripheral). The pairing entry is now `remappr_peer_pair()`
(`subsys/remappr/cluster/include/remappr/peer.h`), which the ESB and BLE peers each implement, and
`CONFIG_REMAPPR_CLUSTER_PEER_PAIR_S` replaces `..._ESB_PEER_PAIR_S`.

**Data path.**

- *Node bus.* `node_bus_ble.c` (`nb_ble_ops`): `tx_start` sends the COBS stream
  in chunks of up to ATT MTU − 3 bytes (a notification on the peripheral, a
  write without response on the central); received chunks go into `rx_rb`. The
  stream is ordered and reliable, so no tag byte and no sequence number. Join,
  election, config sync and the RUCP relay above it are unchanged.
- *Time base.* TIME_SYNC runs over the pipe as on a wire (no beacon). The
  coordinator records capture → arrival per member with link `ble-peer` in the
  `GET_LATENCY` histogram, and `GET_CLUSTER_INFO` reports that link value.
- *Opt-in.* A BLE peer image has no link until the halves are paired, and
  pairing is the per-cluster opt-in: the app shows the latency label before it
  sends PEER_PAIR (my sub-decision: no separate enable flag). The app knows to
  show it from `GET_CLUSTER_INFO` flags bit3 (ruled 2026-12-09): set by every
  BLE peer image, so the label is there before the halves are paired.

*Built (part 3).* The peer GATT service lives in the glue (`peer_ble.c`): a
primary service with UP (notify, its CCC needs encryption) and DOWN (write
without response, needs encryption). After encryption the central exchanges
the MTU (247), finds DOWN and UP, and subscribes to UP (its CCC found on the
way). The pipe is open when the central's subscription is in place; the
peripheral asks Zephyr per connection (`bt_gatt_is_subscribed`), since a host
link could write that CCC too. `node_bus_ble.c` (`nb_ble_ops`) starts each
frame with a 0x00, so the stream resyncs at the next frame after a drop, and
sends it in chunks of ATT MTU − 3. Its `present` is the glue's ready (linked,
encrypted, pipe open). Its `service` op told the glue the election once it had
settled over the link, for the role swap; amended ruling 2 removed both. `remappr_cluster_member_on_peer()`
takes the link value, `REMAPPR_CLUSTER_LINK_BLE_PEER` is 3, and `control_cli`
names it `ble-peer`; the binding's `transport` enum gains `ble-peer`.

*Built (part 5).* The preset scenario `app.remappr.keyboard.nrf52840dk.ble_peer`
(the D6 BLE peer HIL image): the `remappr-ble-peer` snippet (was `app/remappr/ble_peer.conf`) with the `remappr-ble`
snippet, `election_keyboard.conf`, and the `ble-peer` port in
`tests/rigs/peer/ble.overlay`. The flash config store and the control core follow from the config slots of
the memory map input (`REMAPPR_FLASHMAP=nrf52840dk:store`). The image has its size budget, and the BLE peer symbol rules
now match a CI image.

*HIL (part 6, 2026-12-09).* Two nRF52840 DKs on the J-Link consoles, the
coordinator paired to the bench PC over BLE with its input devices grabbed.
Both halves run the same keymap (the cluster shares one config); the
coordinator's matrix is disabled in the bench overlay because that DK reads
phantom presses. Results with the fixes below: pairing and join pass; 1000 of
1000 presses and releases reach the PC, p50 < 8.2 ms, p99 < 32.8 ms, the host
link held throughout; after a reset the half is READY 0.68 s (coordinator) and
1.43 s (follower) after boot; a halted coordinator is replaced in 0.5 s; every
reconnect uses the stored bond, including one with the roles reversed.
Fixed:

- A half that had not sent a report yet did not count its own host link, so
  it never scanned (`remappr_host_link_active()` moves only when a report
  goes out). `remappr_host_link_own_ready()` checks every sink but the cluster
  uplink; the ESB peer had the same check.
- A host that reconnected to its bond was never ready on BLE: its CCCs are
  restored before `connected()`, which then cleared the subscription mask.
  The mask is now read from the link (`ble.c`).
- The central searched for UP after DOWN, but UP comes first in the service,
  so discovery failed and the link dropped.
- On a reconnect the bond keeps the UP subscription and the stack writes it
  again; subscribing a second time failed, so the pipe never opened.
- The peripheral asked for its host-link parameters (latency 30) on the peer
  link; the central now refuses parameter changes there (p50 was < 16.4 ms).
- The unlinked alternation ran in step (see *Unlinked* above).

F8, then: each role swap dropped the link, and while the halves were apart each
one elected itself, so the half with the newer epoch could take the
coordinator back. After a coordinator reset the halves swapped 4 times in
about 10 s before they settled, and a halted coordinator took its role back
about 7 s after it ran again (the ESB 8d-2 class). Ruled 2026-12-09, options 1
and 3: ruling 2 is amended, so the election no longer moves the link's roles
(the swap path and `CONFIG_REMAPPR_CLUSTER_BLE_PEER_SETTLE_MS` are gone); and
the election scores a half by its live host link, with a follower that has
one challenging the main every 2 s, so the host-linked half takes the role
back without a link drop (the coordinator rule of §6, rows 1 and 3). Without
the second part a failover left the half with no host link coordinating, and
no key reached the host. Found on the way: a reconnect could report the UP
subscription before DOWN was found, and a discovery that could not be sent
left the link up and silent, so both halves stayed coordinator; the central
now needs DOWN for its pipe and drops a link whose discovery or subscription
cannot be sent.

HIL with these (2026-12-09): 9 halts of the coordinator (3–16 s) each cost one
drop, the link back as it runs, and the host-linked half coordinating again
3.5–4.5 s later; 3 follower resets READY 0.39–0.58 s after boot; a
coordinator reset READY as follower in 0.70 s and coordinating 4.5 s after
boot; 1000 of 1000 presses and releases, p50 < 8.2 ms, p99 < 32.8 ms, with no
drop or election. Not measured: a coordinator that is the peripheral of the
peer link (the host-linked half scans first after a loss, so the bench never
formed one).

**Mirrors.** `control_cli` and `protocol.ts` get the `ble-peer` link value;
board-gen gets `transport: ble-peer` on `board.clusterPorts` (§3.6); the app
shows the label at its pair action (§7.7).

---

## 9. Any-device clusters

### 9.1 Move the cluster code out of the keyboard

D5 part 2 moved the **follower side** into `subsys/remappr/cluster/`, the part
a mouse member shares with a keyboard follower (ruling 2026-11-26):

- `cluster_fwd.c` (`CONFIG_REMAPPR_CLUSTER_FWD`, `subsys/remappr/cluster/include/remappr/cluster_fwd.h`):
  the forwarder. It diffs each function report against what the coordinator was
  sent and submits only the edges: the keyboard report as KEY usages and
  modifiers, consumer and system control as full-state usages, §F pointer edges.
  An edge commits only once the bus accepts it; a refused one is retried from
  the run loop (`remappr_cluster_fwd_retry`), and a role or uplink change drops
  the caches (`remappr_cluster_fwd_reset`) so every held usage re-emits.
- `cluster_uplink.c` (`CONFIG_REMAPPR_CLUSTER_UPLINK`): the uplink sink in the
  host-link arbiter (§5.4): hysteresis, `cluster_mode`, the same-major rule,
  power follow (§5.8). `remappr_cluster_uplink_poll` reports a switch and the
  image re-drives its own report.

The boundary is the `remappr_hid_sink` the uplink already is: an image drives
the arbiter, the uplink sink hands each report to the forwarder, and the image
owns nothing cluster-side but its run-loop calls (`..._uplink_poll`,
`..._fwd_retry`, `..._fwd_pending`). D5 part 3 added the sink's `.mouse` op
(`CONFIG_REMAPPR_CLUSTER_FWD_MOUSE`, set by the mouse image; the keyboard ops
are `CONFIG_REMAPPR_CLUSTER_FWD_KBD`): buttons as POINTER edges, motion and
scroll summed into MOTION / SCROLL records at report pace (§9.2).

The **coordinator side** followed for resolved input (mode B), as a service that
needs no keyboard: `cluster_coord.c` (`CONFIG_REMAPPR_CLUSTER_COORD`,
`subsys/remappr/cluster/include/remappr/cluster_coord.h`). It is the node-bus input
sink. It keeps what each member holds (keys, the consumer and system-control
usages, buttons) apart per short-id, merges it with the node's own reports onto
the host-link arbiter, sums members' motion (`CONFIG_REMAPPR_CLUSTER_MOTION`,
§9.2), and lets go of all of it on a role change. The image hands it the node's
own reports (`remappr_coord_kbd`, `_consumer`, `_sysctrl`) and provides the
pointer: a queue to the run loop, the members' buttons and motion, and the held
move and scroll directions (`kb_pointer.c`). A keyboard on the node bus always
has it.

A **mouse** has it when the build pins it as the bus's main
(`CONFIG_REMAPPR_NODE_BUS_MAIN`, snippet `remappr-node-bus-main`) and it has the
USB keyboard interface and the behavior engine. A wired keyboard member's keys,
modifiers, media and system keys then go out through the mouse, merged with the
keys on its own buttons. The role is fixed in the build: a config's role is not
read. The mouse offers neither MOTION (cap 13) nor POSITION, so a second mouse runs
alone, and a keyboard's mouse keys and trackball do nothing while it is joined to a
mouse. It serves no config to its members. A mouse without what the service needs,
or a joystick, pinned as the main is a configure error: it would take its members'
input and drop it.

**Mode A** is the service's too (`subsys/remappr/cluster/cluster_place.c`): the
cluster map from the config or from what members declare, their places in it
(over the pure toolkit in `lib/config_blob/decode_cluster.c`), and the resolve of
their raw positions. The image hands it the config (`remappr_coord_map_apply`),
says what inputs the node has, and queues a resolved position, detent or slider
move for its engine. The mouse is mode B only (ruling 8). A follower's own raw
position cache stays in the keyboard, behind two forwarder hooks
(`remappr_cluster_fwd_raw_retry` / `_raw_clear`).

### 9.2 New input kinds

The node-bus input record has a 4-bit kind (`enum remappr_input_kind`,
`lib/node_proto/include/remappr/node_proto_msg.h`). Taken: KEY 0x0, ENCODER 0x1, POINTER 0x2,
CONSUMER 0x3, SYSCTRL 0x4, SLIDER 0x5, and from D5 part 1 MOTION 0x6, SCROLL 0x7,
AXIS 0x8. 0x9–0xF are free.

`REMAPPR_INPUT_POINTER` carries **pointer action edges**, not motion: a key bound
to a mouse button or a move key is forwarded as an edge and the coordinator runs
the accumulator (`app/remappr/src/node/keyboard/kb_pointer.c:17-19`,
`subsys/remappr/cluster/cluster_fwd.c:208`). A trackball member needs real motion, so:

| Kind | Name | Record |
| --- | --- | --- |
| 0x6 | MOTION | `input_id` = `i8 dx` (high byte) \| `i8 dy` (low byte), accumulated since the last send |
| 0x7 | SCROLL | `input_id` = `i8 v` \| `i8 h`, as MOTION |
| 0x8 | AXIS | `input_id` = `i16 value` (absolute; a lost event heals at the next move); the axis rank in the 3-bit `seq` field |

The record stays the fixed 6 bytes, recognised by its length
(`node_bus_rx.c`), so the codec does not change. All three kinds are sent with
`pressed` = 0: a relay that predates them tracks any record with `pressed` = 1
as a held key it would release on a departure, and a current relay skips the
three kinds in its press tracking (`nb_track_press`). `lib/node_proto/input_motion.c`
packs and unpacks them (`remappr_input_pair_pack` / `remappr_input_axis_pack`).

Rulings (2026-11-26):

1. **MOTION fits the fixed record.** Only the 16-bit `input_id` is free, so a
   delta is `i8 dx | i8 dy`. Each half saturates and the sender carries the
   remainder into its next record, so no motion is lost, only spread. A wide
   record comes later, and only if HIL shows lag.
2. **No cluster tick.** Nothing in the cluster has one, so a member coalesces
   at its own report pace: at most one MOTION and one SCROLL record per report,
   so a 1 kHz sensor does not flood a UART.
3. **The member owns acceleration and DPI.** Acceleration needs per-sample
   speed, which only the member sees, and TBL_MOUSE is the member's own table.
   The coordinator adds the deltas it receives and does no shaping.
4. **AXIS rank rides `seq`.** The rank is the member's resolved report axis
   (0–7) in the 3-bit `seq` field, which no receiver reads; the value is the
   i16 `input_id`. No new HELLO tail.
5. **Joystick deferred.** Gamepad buttons and the hat have no kind, so the
   joystick member is out of D5 (its HIL needs only the mouse). The AXIS kind
   stays on the wire for it. (A joystick is a member since 2026-12-29, with
   function reports, below; it does not use AXIS.)

**What D5 part 3 built** (2026-11-26):

- **Member** (`subsys/remappr/cluster/cluster_fwd.c`, hidden
  `CONFIG_REMAPPR_CLUSTER_FWD_MOUSE`, defaulted on by the mouse image once it
  has `CONFIG_REMAPPR_CLUSTER`): the mouse's coalesced report goes through the
  host-link arbiter as today, and the uplink sink's `.mouse` op hands it to
  `remappr_cluster_fwd_mouse`, so records leave once per report. Each changed
  button is a POINTER edge (op `REMAPPR_MOUSE_KEY`, the button in the low
  byte). Motion and scroll add to int32 sums; each pass sends at most one
  MOTION and one SCROLL record (`remappr_input_pair_pack`), and a record's part
  leaves the sum only once the bus accepted it. What is left keeps
  `remappr_cluster_fwd_pending` true and goes out one record per
  `remappr_cluster_fwd_retry`, the run-loop calls a keyboard already makes. A
  new coordinated stretch drops the sums and resends held buttons; the release
  report the arbiter sends as it leaves the uplink still goes out.
- **Parent check** (ruling 6): the mouse's uplink is ready only while
  `remappr_node_bus_upstream_caps()` has cap 13, so under a parent without it
  the member types alone through the same hysteresis as a lost link. That is a
  mouse. A keyboard with a pointer (hidden
  `CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE`) has its uplink under any parent: its
  keys, media and system keys go through, and the forwarder drops its motion
  and scroll and sends no button while the parent lacks cap 13. When the bit
  comes, by a new HELLO, a button still held is pressed and one that went up
  meanwhile is released; no motion from before is sent.
- **Coordinator** (`cluster_coord.c`, `kb_pointer.c`, hidden
  `CONFIG_REMAPPR_CLUSTER_MOTION` = HID mouse interface + keyboard HID +
  cluster): MOTION and SCROLL are summed under a spinlock on the node_bus RX
  thread, the run loop is woken, and the next `remappr_coord_tick` adds the sum to
  the pointer accumulator unshaped. They never take an input queue entry, so a
  motion flood cannot drop a key release. Pointer edges carry their source id
  through the input queue, and buttons are held per source (the coordinator's own
  keys as one more source), so one source's release never clears another's
  hold. The node advertises cap 13; AXIS and unknown kinds are still dropped.
- **Images**: only `nucleo_u5a5.bench14.node_bus_main` builds the coordinator
  side (node bus + HID mouse). Part 4 added the member image,
  `mouse.nrf52840dk.node_bus` (`node_bus_member.conf` plus the board's upstream
  port on uart1, `tests/rigs/node_bus/nrf52840dk_member.overlay`). The
  mouse starts the node bus and registers the uplink at boot; each loop pass
  polls the uplink and calls `remappr_cluster_fwd_retry`, and while records are
  owed the loop wakes one report period later (the set rate, else the pointer
  interface's poll period), so leftover motion drains at report pace. A link
  switch takes effect on the next report. The keyboard forwarder is not linked
  into the mouse; the plain mouse images stay byte-identical.
- **Test**: `tests/cluster_mouse` joins the real member forwarder and uplink
  sink to the real coordinator sink and accumulator over a stubbed bus: motion
  with remainder carry, remainder joining the next report, scroll, button
  edges, per-source buttons, a parent without cap 13, a refused record, a
  1000-record motion flood with a key and a button release behind it, AXIS
  dropped. `tests/cluster_uplink` runs the member's side through the real
  host-link arbiter, as a mouse and as a keyboard with a pointer: what goes to
  the coordinator, and what goes down the member's own USB cable.

**Function reports** (`REMAPPR_PKT_FN_REPORT` 0x28, 2026-12-28). A gamepad is
a whole state, not a stream of edges, so a member sends its 17-byte report in one
CONTROL packet instead of input records (ruling 5's gap; AXIS stays unused).

- **Payload**: `u8 fn` (the number of the function's `REMAPPR_FN_*` bit, 4 =
  gamepad), `u8 instance` (only 0 so far), `u8 seq` (diagnosis), the report.
  38 bytes on the wire, 380 us at 1 Mbaud. `src` is the member's cluster
  short-id; the coordinator takes a report only through the port it granted that
  id on, from a child that shows cap 21.
- **Order**: a report never enters a TX queue. The newest state of each source
  waits beside it and leaves only when the queue is empty, so a key waits for
  one report on the wire at most, per hop, and the heartbeat, time sync and
  config sync always go first.
- **Rate**: changes of axes alone are 2 ms apart; buttons and the hat go at
  once. While anything is held the state is repeated every 250 ms.
- **Power** (§5.8): a repeat is not input, or a throttle left off centre would
  keep the cluster awake. A relay and the coordinator remember, per member, the
  state that last counted, and count a report when a button or the hat differs
  from it or an axis moved more than 1/32 of its half travel. So a state whose
  first report was lost counts when its repeat arrives, and the jitter of a
  parked axis never does. (An axis off its rest still holds the level at IDLE,
  by the member's HELD flag, as it does on a joystick alone.)
- **Relay**: passes the newest report of up to four members on under their own
  ids. The frame is broadcast with hop limit 0, so a node that does not know
  the packet drops it.
- **Build**: `CONFIG_REMAPPR_NODE_BUS_FN_REPORT`
  (`subsys/remappr/node_bus/node_bus_fn_report.c`), wired links only and off in
  every image but a coordinator with a gamepad interface and a member with gamepad
  controls. Tests: `tests/fn_report` on a modelled wire, and two `cluster_sim`
  scenarios.

**The coordinator's gamepad** (`subsys/remappr/cluster/cluster_gamepad.c`, hidden
`CONFIG_REMAPPR_CLUSTER_GAMEPAD`, 2026-12-28). A keyboard on the node bus with the
gamepad USB interface shows its host one gamepad, made of its own and those of up to
four members (a fifth is ignored, with one warning). It needs no gamepad controls of
its own.

- **Buttons and hat** are held by whoever holds them; opposite directions cancel.
- **An axis** belongs to the gamepad that moved it last (by more than 1/32 of its half
  travel, so jitter never takes it) and follows that one exactly. An owner keeps it
  until it has been still for 250 ms, so two sticks moved at once do not flicker. A
  stick that is let go takes nothing, nor does its swing through the centre (up to a
  quarter of the half travel on the other side; further is a move at once). One on such
  a way takes the axis only if it is still off centre 250 ms later (so a throttle pulled back on a second
  gamepad moves the host's axis 250 ms late the first time, then at once). An owner at exactly 0 for 250 ms gives
  the axis to another that is off centre (ruling 2026-12-28).
- **Leaving**: a member that departs, or a role change, lets go of what it held; its
  axes go at once to the one furthest off centre, else 0. A member that is not at rest
  and does not repeat it is let go too, after the bus's own departure time (the longer
  BUSY grace where the build has it) plus 500 ms: 1.5 s or 3 s.
- **The host** gets a report only when the merged state differs from what it last
  took. A refused one is tried again after 10 ms, then ever more slowly up to 1 s, with
  the newest state. When the active link changes, or a host goes and comes back, it
  gets the current state again.
- **Threads**: the node-bus thread stores, the run loop merges and sends, after the
  node's own inputs.
- **Images**: `nucleo_u5a5.bench14.gamepad_main`. Tests: `tests/cluster_gamepad`, and
  `tests/node_traces` (`cluster_gamepad`, and `members_gamepad` for a coordinator
  without gamepad controls) over the real bus.

**A member's gamepad** (`cluster_fwd.c`, hidden `CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD`,
2026-12-29). A node on the node bus with gamepad controls sends their state to its
coordinator: a joystick, or a keyboard with them.

- **Gate**: the parent shows cap 21 and the gamepad function bit
  (`remappr_node_bus_fn_report_taken()`; a relay repeats its own parent's answer). The
  loop is woken when the parent greets again, so a new answer counts at once.
- **A joystick** under any other parent is alone, on its own host link, through the same
  hysteresis as a lost wire.
- **A keyboard** with a gamepad (`CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE`) types through any
  parent. Its gamepad then does nothing, not on its own USB cable either; the newest
  state is kept and goes out once the coordinator has a gamepad.
- **What is held follows the link**, with nothing touched: to the coordinator when it
  comes, back to the node's own host when it goes, and to the coordinator again after a
  rejoin. The bus forgets the state with the parent, so the forwarder hands it over again
  in every loop pass; the bus sends only what the parent does not have. Unlike a held key
  (§5.4), a held gamepad is not kept off the new link: its report is a state, not a press.
- **Images**: `joystick.nrf52840dk.node_bus` (`node_bus_member.conf` plus the rig's
  upstream port), and `nucleo_u5a5.bench14.gamepad_main` when another node leads. Tests:
  `tests/cluster_uplink` (the gate), `tests/node_safe_mode` (`member.joystick`: the real
  joystick and node bus, the test plays the coordinator), `tests/node_traces`
  (`member_gamepad`).

Resolved keyboard usages (tap B) ride the record's 16-bit `input_id`, so the
international and LANG usages 0x78..0xA7 already fit. The coordinator sends them
on its own host link through the KBD_EXT path (§2.3), and CLUSTER_UPLINK carries
every function's reports, KBD_EXT included.

### 9.3 New caps bits, the HELLO tails and the roster cluster id

Caps bits are taken through bit 12 (`REMAPPR_NODE_CAP_SLIDERS = 1u << 12`,
`node_proto_msg.h:380`). Appended:

| Bit | Name | Meaning |
| --- | --- | --- |
| 13 | MOTION | sends/accepts MOTION and SCROLL (`REMAPPR_NODE_CAP_MOTION`, D5 part 1) |
| 14 | AXES | sends/accepts AXIS (`REMAPPR_NODE_CAP_AXES`, D5 part 1) |
| 15 | CLUSTER_ID | HELLO carries `u64 cluster_id, u8 id_source, u32 function_bits, u8 fw_major, u8 fw_minor, u8 fw_patch`; ROSTER_SYNC carries the coordinator's `u64 cluster_id, u8 id_source` |
| 16 | SIDE | HELLO carries `u8 side, u8 side_source` |
| 17 | RUCP_RELAY | accepts `PKT_RUCP_RELAY` (§7.3) |
| 18 | EVENT_STAMP | INPUT_EVENT records carry a coordinator-time capture stamp (§5.10) |
| 19 | POWER_LEVEL | HEARTBEAT carries a power byte after the status tail: level (bits 0–1), HELD (bit 2) (§5.8) |
| 20 | SIDE_STATUS | HEARTBEAT carries the side tail (`REMAPPR_NODE_CAP_SIDE_STATUS`, §5.2) |
| 21 | FN_REPORT | to a child: function reports (§9.2) reach a coordinator that takes them; to a parent: this node may send them (`REMAPPR_NODE_CAP_FN_REPORT`) |

**Member records ride HELLO, not the roster** (ruling 2026-11-19). A per-entry
roster tail (uid, side, function bits, version, battery: 17 bytes) does not fit:
16 members need 272 bytes and one CONTROL payload holds 128. So each member
describes itself in its own HELLO, after the slider tail and in this order: the
cluster tail (CLUSTER_ID, 16 bytes) and the side tail (SIDE, 2 bytes). A relay
restates a descendant's HELLO verbatim to the coordinator as NODE_DESCRIPTOR,
so the coordinator learns every member (today a relay sends it for mode-A nodes
only; D3 part 3 sends it for every node, for GET_MEMBERS); battery stays on
BATTERY_STATE. HELLO is at most 55 bytes.

**Who sets MOTION and AXES** (ruling 6, 2026-11-26). A member sends MOTION,
SCROLL or AXIS only to a parent that advertises the bit. A coordinator sets
bit 13 only when its image builds the HID mouse interface; without it the bit
stays clear and a mouse member runs alone on its own host link.

Amended 2026-12-28 for a member with more than one function: it sends what its
coordinator can take. A keyboard with a pointer types through a coordinator
without bit 13, and its pointer does nothing meanwhile, not on its own USB
cable either: a node uses one link at a time (§5.4). The same holds for a
gamepad and bit 21 with the gamepad function bit (2026-12-29). Over an ESB peer (§8.4)
its pointer reports still go out on the radio, and the coordinator drops them.

Since D5 part 3 a node with `CONFIG_REMAPPR_CLUSTER_MOTION` sets bit 13 in its HELLO; nobody
sets bit 14, and the coordinator drops kinds it does not handle
(`cluster_coord.c`).

**Who sets FN_REPORT.** The coordinator, while something takes the reports.
A member sees only its parent, so a relay repeats its own parent's answer to its
children: cap 21 and, of the function bits, the gamepad's. When the answer
changes it sends each joined child that has the bit a new HELLO, at most one per
100 ms. The child's HEARTBEAT flags name the answer it holds (bits 1 and 2), and
the parent greets again while that is another one: a lost HELLO heals, also when
the child's own HELLO crossed it. A relay without the packet shows no bit, so
nothing is sent through it.

ROSTER_SYNC carries only the coordinator's id: its old reserved byte becomes a
flags byte, and bit 0 (`REMAPPR_ROSTER_FLAG_CLUSTER`) says `u64 cluster_id, u8
id_source` follows the entries (before the election MAC). Old readers ignore the
byte and the trailing bytes. A peer without the bits gets today's bytes.

Adoption (§5.1): a follower takes the coordinator's id from ROSTER_SYNC when
the pure rule allows it (`remappr_cluster_id_should_adopt`,
`lib/node_proto/include/remappr/cluster_id.h`); any node takes a neighbour's id from its HELLO
when that id's source outranks its own; a coordinator that adopts floods the
roster again.

### 9.4 Real per-node UID

Replace the synthetic HELLO UID (`node_bus.c:1078-1083`) with a 64-bit hash of
the full hwinfo device id the radio link already reads (`radio_link.c:798`). The
STM32 id is 12 bytes and nRF ids are 8; hashing the whole id keeps every chip's
UID unique at a fixed 8 bytes (FNV-1a 64, `subsys/remappr/node_uid/include/remappr/node_uid.h`), so one
value serves HELLO, GET_MEMBERS, the personality-map tail and the app's device
key (ruling Q10). The UID length on the wire is already variable (`uid_len`,
`REMAPPR_HELLO_UID_MAX`), so this is a value change, not a format change. The
election tiebreak keeps its own node-id-derived UID (`nb_elect_cfg.self.uid`),
so who wins an election does not change. Static TBL_CLUSTER entries keyed by the
old synthetic UID stop matching; the self-describing join (node plan §8.1) places
the member instead, and the app rewrites TBL_CLUSTER with real UIDs (§7.6).

---

## 10. Phases

Each phase lands on its own, keeps twister green per commit, and has a HIL gate.

### D1 — Shared runtime, keyboard on `device_config`

- **Goal:** one device runtime; the keyboard applies config through
  `device_config`, and its boot reads the stored config (`.config_load`);
  role observer list. Booting every image through `remappr_boot_run()` moved
  to D2 (§3.3).
- **Files:** `subsys/remappr/device_runtime/` (new), `subsys/remappr/device_config/`,
  `app/keyboard_node/src/{kb_config,kb_control,main}.c`, `app/mouse/src/`,
  `app/joystick/src/`, `subsys/remappr/node_bus/node_bus_roster.c`.
- **Wire:** none.
- **Also:** `device_runtime` selects `REMAPPR_CONTROL_AUTH_WIRED`, so release
  builds of the mouse and joystick get the keyboard's checks (§4.3); every
  settings key keeps its path (§3.5).
- **Tests:** manifest and personality-map snapshots per image, byte-identical
  before/after; device_config accept-missing test; boot test with `.config_load`;
  a settings-key snapshot per image (same keys before/after); negative release
  builds for mouse and joystick with auth off.
- **HIL:** U5A5 keyboard boots, types, takes a push; mouse and joystick on the
  nRF52840 DK unchanged.
- **Landed so far:** `subsys/remappr/device_runtime` with the control
  transports, control auth, the two shared system actions and the input
  callback's never-blocking queue put; keyboard_node, mouse and joystick use
  it, and `REMAPPR_CONTROL_AUTH_WIRED` follows it. The node bus tells a
  link-time list of role observers (`REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE`)
  instead of one callback; the radio link is one of them.
  `device_config` has the accept-missing-personality flag and a store
  open/load split for the boot path; the keyboard's boot reads its stored
  config (`.config_load`).
  The keyboard's tables (TBL_MOUSE, TBL_RADIO, TBL_AUTOCORRECT,
  TBL_ACTION_BINDING, and as one consumer the role flags, TBL_CLUSTER_SEC,
  TBL_LINK_PROFILE, `fwd_mode` and TBL_CLUSTER) are config consumers; they
  still live in `app/remappr/src/node/keyboard/kb_config.c`; D5 part 2 left
  them there (only the follower side moved, §9.1).
  Control verbs are wired through a contributor list
  (`REMAPPR_CONTROL_CONTRIBUTOR_DEFINE`, `subsys/remappr/control/include/remappr/control_contributor.h`):
  the parts, the host values, the RGB, haptic and OLED services and the radio
  link (error counters, unpair) each wire their own verbs into whichever
  control core the image has, and the keyboard's own verbs are one more
  contributor.
  The keyboard's config store, store gate, COMMIT, recovery and §24 seed are
  `device_config`'s: `kb_config.c` is the keyboard's
  `remappr_device_config_desc` (`accept_missing_personality`, which also takes
  a TBL_PERSONALITY that declares UNKNOWN; `recovery`; a `seed` hook), and its
  boot opens the store with `remappr_device_config_open()` /
  `remappr_device_config_load()`. GET_DIAGNOSTICS stays the keyboard's own
  source, and stays off on the keyboard: `device_config` no longer implies it,
  the mouse, joystick and dongle turn it on themselves.
  The node bus sizes its CONTROL handler table from the services built in;
  `REMAPPR_NODE_BUS_CTRL_HANDLERS` is the app's extra slots.

### D2 — `app/remappr`, presets, CI matrix, delete old apps

- **Goal:** one app dir; presets build every image; every image boots through
  `remappr_boot_run()` with `.config_load` from the one `main` (the mouse, the
  joystick and the keyboards without safe mode included, §3.3);
  `priority_class` orders module start; old dirs deleted per preset after its
  gate.
- **Files:** `app/remappr/` (new), `.github/workflows/ci.yml`,
  `tools/cluster_sim/`, `tests/hil/`, snippets that name `app/keyboard_node`,
  every `<app>_` user in §3.5 (board-gen's `-D<app>_SHIELD` in the client,
  `app/*/sample.yaml`, CLion presets, `bench-tools/`, the update tooling).
- **Wire:** GET_PERSONALITY_MAP `function_bits` tail.
- **Tests:** CI builds every preset × board; size gate per preset (§11); the
  symbol-absence check (invariant 1) for every feature a preset turns off.
  Landed: the hardware job builds all 49 scenarios, gates the 35 hardware
  images on `tools/ci/size_budget.json` and runs `tools/ci/symbol_absence.py`
  (43 rules, every image clean at landing).
- **HIL:** each preset on its bench board before its old dir is deleted.

### D3 — Cluster identity, side, uplink, alone, NS_CLUSTER, relay

- **Goal:** cluster id and side in settings (with the optional lock); side-stable
  numbering; CLUSTER_UPLINK sink with failover hysteresis and release on switch
  (§5.4); alone mode + automatic fallback; CONFIG_SYNC on real images, filtered
  by feature bits; cluster power (§5.8); version skew (§5.9); capture stamps
  (§5.10); NS_CLUSTER; `PKT_RUCP_RELAY` with reads-plain / writes-sealed (§7.3);
  nested frames through the dongle; the board-gen `sides` contract (§3.6);
  latency histograms (§11.1).
- **Files:** `subsys/remappr/cluster/` (new), `subsys/remappr/node_bus/`,
  `subsys/remappr/host_link/`, `subsys/remappr/control/`, `tools/control_cli`.
- **Wire:** NS_CLUSTER 0x0C, PKT 0x23, caps 15–19, GET_LIMITS bits 21–23,
  personality-map `cluster_id`/uid tail, HELLO cluster and side tails,
  ROSTER_SYNC cluster id (§9.3).
- **Tests:** `tools/cluster_sim` scenarios (its per-direction delay queue from
  #188 makes link flaps scriptable): coordinator swap keeps numbering; follower
  falls back to alone after the hysteresis and back, with no double or stuck
  key; relay reaches a follower; an unsealed write over the relay is refused;
  nested relay; a held follower key keeps the coordinator awake; cross-member
  tap-hold resolves by capture time under injected jitter; a member with another
  major runs alone.
- **HIL:** U5A5 + U575 wired split over USART: one device in `control_cli`,
  coordinator swap, unplug fallback.

### D4 — Transport vtable, SPI, I2C (can run in parallel after D1)

- **Goal:** `remappr_clink_ops`, `remappr,cluster-port`, `direction: auto`, SPI
  and I2C backends.
- **Wire:** none (framing unchanged).
- **Tests:** UART regression under the vtable; SPI/I2C emulator tests.
- **HIL:** U5A5 ↔ U575 over SPI and I2C, < 2 ms added p99.

### D5 — Any-device clusters

- **Goal:** cluster code on function reports; a mouse member in a keyboard
  cluster (MOTION/SCROLL); real UID. The UID is already real under
  `CONFIG_REMAPPR_CLUSTER` (§9.4).
- **Wire:** kinds 0x6–0x8, caps 13–14 (§9.2, §9.3), real UID value.
- **Rulings (2026-11-26):** the five in §9.2 and the one in §9.3, plus:
  7. **Host HID descriptor:** the coordinator's mouse interface is a per-preset
     opt-in (the `bench14.hid_mouse` preset has one); no runtime re-enumeration
     when a mouse member joins.
  8. **Mode B only** for the mouse in D5: buttons travel as POINTER edges,
     motion and scroll as MOTION and SCROLL.
- **Out of D5:** the joystick member (ruling 5; built 2026-12-29, §9.2); the AXIS
  kind is on the wire but nobody sends it.
- **PRs, in order:** (1) wire: kinds 0x6–0x8, caps 13–14, codec helpers;
  (2) move the follower forwarder and the uplink sink to
  `subsys/remappr/cluster/` (the coordinator's resolve/place stays in the
  keyboard, §9.1), keyboard byte-identical; (3) mouse uplink: the member's uplink takes mouse ops,
  the coordinator sets cap 13 and handles MOTION/SCROLL (done, §9.2); (4) mouse
  member on the nRF52840 DK (node bus on the mouse image, its run-loop calls,
  node-bus overlay, size budget; done, §9.2); (5) HIL.
- **Watch:** the coordinator sums incoming motion under a spinlock, not one
  queue entry per record (a full queue would drop a release); buttons tracked
  per source in the pointer accumulator; the plain mouse image's ROM budget
  (133,120 B) is untouched, and the node bus (about 24 KB) is the member image's
  own (`mouse.nrf52840dk.node_bus`); config sync stays keyboard-only.
- **HIL:** keyboard + mouse DK wired as one device; trackball motion through the
  coordinator.

### D6 — ESB peer, then BLE peer; coordinated-over-dongle measured

- **Goal:** wireless members (supersedes node plan §1.6 / A.6).
- **HIL:** two free nRF52840 DKs as ESB-peer halves; latency p99 < 5 ms; then the
  BLE peer (off by default, measured against its own budget, §11.1);
  coordinated-over-dongle measured before it is offered.
- **Parts (ESB peer, §8.4):**
  1. One owner of the ESB driver with a runtime role switch; both roles in one
     image; `CLUSTER_ESB_PEER` Kconfig and symbol rule.
  2. Mini-hub: the per-period TX window, pairing (`PEER_PAIR`, the action
     binding) and the symmetric bond; `control_cli` and `protocol.ts` mirrors.
  3. The `esb-peer` clink backend: node-bus frames over CTRL (`0xE3`); join,
     heartbeat and relay over the radio.
  4. Inputs: the native packets with the peer-only capture age, mapped into the
     coordinator's per-source merge (keyboard and mouse).
  5. Time base from the beacon; the latency histogram per member.
  6. The two-DK preset scenario and its size budget.
  7. HIL on the two DKs: join, typing, a lost link, a role swap, p99 < 5 ms.
     The first run passed join, typing and a lost link and missed p99 (fixes
     #260, #261; the ACK-payload link below).
  8. ACK-payload link (§8.4): (a) the PHY: the hub in receive with ACK
     payloads, the follower transmit-only; (b) `lib/peer_link`, the follower
     core, with unit tests against a fake hub; (c) the glue on both ends, the
     echo time base, the channel dwell and sweep, and removing the windows;
     (d) HIL again: p99 < 5 ms, the failover role swap.
- **Parts (BLE peer, §8.5, ruled 2026-12-09):**
  1. Build and identity: the *peer cluster link* choice,
     `CONFIG_REMAPPR_CLUSTER_BLE_PEER`, the peer identity after the host
     slots, the connection limit and the symbol rule. Only BLE peer images
     grow.
  2. Connection manager: advertising and scanning (pairing window and
     bonded), the last link's roles, reconnect, and the role swap on an
     election change; PEER_PAIR, `&peerpair` and a bound button reach it. A
     pure core for the role and link state, with unit tests (2a), and the
     Bluetooth glue (2b).
  3. The `ble-peer` cluster-link backend (`node_bus_ble.c`): the peer GATT
     service (moved here from part 2, beside the data path it carries), its
     discovery and subscription, the byte pipe,
     port presence, TIME_SYNC over it, the `ble-peer` link value in
     `GET_LATENCY` and `GET_CLUSTER_INFO`; `control_cli` mirrored.
  4. Client (PR to `feat`): the `ble-peer` link value in `protocol.ts`,
     `transport: ble-peer` on `board.clusterPorts`, the latency label at the
     pair action.
  5. The two-DK preset scenario and its size budget.
  6. HIL on the two DKs (§8.5 ruling 8): join, typing, a lost link, a role
     swap; p50 and p99 reported.

### D7 — Inferred sides, conflicts, deferred-init matrices

- **Goal:** USB-half and complement inference; conflict rules (two strapped
  lefts, two app-set sides); side-gated part deferred init.
- **HIL:** reversible-PCB build on both bench Nucleos.
- **Rulings 2026-12-08** (§5.2): all seven taken as recommended.
- **Parts:**
  1. Side resolution: a pure core (claimed side, effective side, conflict)
     with unit tests; `cluster.c` gets the remembered key, the USB-half rule
     (host-link observer), the complement, `SET_SIDE` 0xFF clearing both
     keys and the re-HELLO on a change; the HEARTBEAT side tail; the
     `GET_CLUSTER_INFO` flag; `control_cli` mirrored. Only cluster images
     grow.
  2. Client: the flag and the side source in the cluster view, a warning on a
     conflict (client PR to `feat`).
  3. Board-gen: `usbSide` in JSON → devicetree; the `usb-side` binding.
  4. Side-gated parts: part `side` in JSON → devicetree (the client schema
     refuses it until then), the part registry holding them unsettled until
     the side is known (§2.2), once per boot; the same-image split shield.
  5. HIL: the U5A5 and the U575 on the node-bus USART, one image, a jumper
     as the strap on one, the U5A5's USB with control HID only, the slider
     side-gated; strap, USB-half, complement, remembered side across a cable
     move, both conflicts.

---

## 11. Risks

- **Per-image flash, RAM and storage.** The single app must not grow any image.
  A size gate per preset in CI fails a PR that grows an image beyond its budget,
  and every buffer and partition is sized from that image's configuration
  (invariant 1).
- **ESB and BLE are exclusive on the coprocessor tier.** An STM32 + coprocessor
  half cannot run an ESB peer link and BLE at once (§8.3).
- **Shared TDMA keyboard ticks.** Two keyboard halves on one dongle share the
  keyboard sub-slots (`radio_proto.h:363-392`); coordinated-over-dongle may add
  a slot of latency.
- **BLE connection interval.** The shortest BLE interval is 7.5 ms, already over
  the < 5 ms radio budget; BLE peer gets its own budget and is off by default
  (§8.3, §11.1).
- **Wireless peer encryption.** A half-to-half radio link must be encrypted and
  bonded like a dongle link; the pairing action (§5.6) covers it.
- **Failover is mode B unless the keymap is replicated.** If the coordinator dies
  and the follower takes over without the whole-board keymap, it can only run
  mode B. CONFIG_SYNC on real images (§5.5) closes this.
- **Migration churn.** CI, the HIL rig script, `control_cli`, snippets and docs
  name the old app dirs; D2 updates them per preset (§3.5).
- **Lost state on update.** A settings key or slot layout that changes in the
  move would reset a user's keymap or bonds on the first update; the
  settings-key snapshot (D1) and the migration rule (§3.5) guard it.
- **Uplink flaps.** A marginal wire would type keys twice or leave them held
  without the hysteresis and release rules (§5.4).

### 11.1 Measuring latency

Ruling Q12: both, for different jobs.

- **Firmware histograms (every run).** Each event carries its capture stamp in
  coordinator time (§5.10); the coordinator records capture → host-submit
  latency per member and per transport in log2 buckets, served by
  GET_DIAGNOSTICS (append-only tail) and printed by `control_cli diagnostics`.
  CI's `cluster_sim` checks them against the budget; the HIL gates read them.
- **GPIO + logic analyzer (calibration).** A test build toggles a pin at capture
  and at USB submit on the coordinator; a logic analyzer measures the true
  latency once per transport and checks the histogram against it.
- **Budgets:** wired < 2 ms added p99, ESB peer < 5 ms p99, BLE peer its own
  budget (≥ 7.5 ms, reported, not gated).

---

## 12. Later roadmap (not in D1–D7)

Each becomes a new function bit (§2.3) when it is built. Streams stay
member-local: a cluster forwards control and input, never audio or image data.

- **Audio.** USB Audio Class sound card; mixer controller (knobs and sliders
  as host volume controls); wireless audio; sound on the device (clicks, alerts).
- **MIDI.** USB MIDI function; keys, knobs and sliders as MIDI controls.
- **Stream deck.** Keys with displays; a bulk vendor function for key images.
- **Sim gear.** AXIS16 (16-bit axes); PID force feedback (PID_FFB).
- **Pen / touch.** Digitizer function.

## 12b. Cross-plan alignment

- **`docs/plans/firmware-update-plan.md`** (v0.7, D1–D15 ruled; on `main` since PR #167). One image per preset per board, which matches D14/D15
  (every keyboard has its own build; hardware stays in the build). USB updates
  both chips (`remappr-forward`): the coprocessor sub-image is a preset's
  sysbuild child, so the forward path is unchanged. Updates through the dongle
  (D3) use the same relay this document nests (§7.4); a relayed cluster member
  is just one more `target_node`.
- **Third-party non-Nordic radio ports.** For chipsets pairing a host MCU with
  a non-Nordic radio, `app/remappr` and the coprocessor tier must stay
  chip-agnostic: the radio PHY seam (`subsys/remappr/wireless/include/remappr/radio_phy.h`) and the SPI
  link v2 verbs are the only contract between host and radio chip, and
  `src/coproc/` is one implementation of it, not the definition.
- **Bench reality for the HIL gates.** U5A5 and U575 Nucleos (wired split over
  USART, later SPI/I2C), nRF52840 DKs (mouse, coprocessor), a dongle DK and the
  dongle stick, a J-Link. No nRF54 DK. The ESB-peer split (D6) needs two free
  nRF52840 DKs.

---

## 13. Rulings (2026-11-14)

The v0.1 open questions and the v0.2 additions, ruled by the user:

| # | Question | Ruling | Where |
| --- | --- | --- | --- |
| Q1 | Build-id lock | Both, configurable: `CONFIG_REMAPPR_CLUSTER_ID_LOCK` (default n) | §5.1 |
| Q2 | Merge of two minted ids | A wire is enough, unless a cluster PSK is set | §5.1 |
| Q3 | Member layout offsets | TBL_CLUSTER (table 21), v2 adds the side map | §7.6 |
| Q4 | BLE peer latency | Built after ESB, off by default, app opt-in labelled ≥ 7.5 ms | §8.3 |
| Q5 | Runtime function disable | No: the function set is build-time only | §2.3 |
| Q6 | Cluster size | Kconfig, default 16; dongle pipes limit dongle-only | §5.7 |
| Q7 | Half-pairing UX | Both: the radio pair binding and an app button | §5.6 |
| Q8 | Cluster power | Configurable; wired → the coordinator decides, wireless → own clock + held flag | §5.8 |
| Q9 | Version skew | Caps-gated wire; coordinated needs the same major; feature-bit-filtered config | §5.9 |
| Q10 | Identity | One 64-bit hash of the hwinfo id everywhere | §9.4, §7.5 |
| Q11 | Factory reset of one member | Leaves the cluster; wired rejoins, wireless re-pairs | §5.6 |
| Q12 | Latency measurement | Firmware histograms and a logic-analyzer calibration | §11.1 |
| Q13 | Relay security | Reads plaintext; writes as on the member's USB (sealed when its auth is on; amended 2026-12-16) | §7.3 |
| Q14 | Cross-member event order | TIME_SYNC capture stamps | §5.10 |
| Q15 | Uplink failover | Hysteresis (default 200 ms) and release on every switch | §5.4 |
| Q16 | Mouse/joystick boot path (2026-11-18) | Through `remappr_boot_run()` in D2, not D1: no dead role/module code before the single `main` | §3.3, §10 D2 |

No question is open. The plan still needs the user's approval before D1 starts.
