# Dongle connect + remote pairing — HIL bench procedure

On-device test plan for the dongle work that is **software-complete but
HIL-unproven** (native_sim + dongle_hub suites pass; the `nrf52840dongle` image
links; app vitest + typecheck pass; zero on-device runs). Run this once the
dongle is on the bench. Each step lists the expected result and the failure
signal to watch for.

Covers, in order shipped:
1. **Dongle self-identification** (§7.2) — a host recognizes the dongle as
   `role = dongle` and lands on the node roster instead of "not a Remappr
   device".
2. **Remote pairing verbs** (§5.9) — `OPEN_PAIR_WINDOW` (0x03) + `FORGET_NODE`
   (0x04): pair / forget a node from the host, no physical button.
3. **Fast dongle connect** — the legacy probe is capped at 400 ms.
4. **Multi-firmware HID** — the Electron app surfaces other firmware families too.

The pure decode/flood/dispatch and the wire builders are already unit-tested
(`tests/dongle_hub` 23/23, control-client vitest 57/57); this proves the on-air
+ transport legs only.

## Targets & build/flash

| Board | Image | Build |
|---|---|---|
| nRF52840 dongle | the receiver/hub | `west build -p always -b nrf52840dongle --sysbuild app/remappr -- -DFILE_SUFFIX=dongle -DREMAPPR_FLASHMAP=nrf52840dongle -Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/dongle/nrf52840dongle.overlay` → `build/merged.hex` (MCUboot + the app) |
| A node (to pair) | keyboard_node, radio personality | per [control-auth-bench.md](control-auth-bench.md) / split-tier bench |

Flash the dongle over **USB DFU** (it has no debugger): hold the dongle's button
while plugging in to enter the bootloader, then push the built `zephyr.hex`/uf2
with the proven nrfutil recipe (memory `hil-nrf-tooling` — DFU recipe works;
`hil-dongle-receiver-debug` for the CDC/NVS partition gotchas). Serial console is
the primary observability; fall back to the status LED (blue = pairing window
open, per `app/dongle/src/led.h`).

Host side uses the golden CLI `tools/control_cli/control_cli.py` (needs
`pip install hidapi`; Linux needs hidraw access to a `0x1209` device). The app is
the Electron renderer (`remappr`) with the control client
(`remapprClientFirmware`). VID `0x1209`, dongle PID `0x0002`, keyboard PID
`0x0001`.

## A. Dongle self-identification (§7.2)

1. Flash a reflashed dongle, plug it in (no nodes paired yet is fine).
2. `python tools/control_cli/control_cli.py --pid 0x0002 info`
   - **Expect:** the device answers (after the legacy probe is dropped, the CLI
     falls back to the universal COMMON `GET_DEVICE_INFO` on target 0) and prints
     `role : dongle` plus `personality`. proto_max = 2.
   - **Fail signal:** "device-info payload too short", a timeout, or
     `role : node` → the COMMON self-discovery branch in `dongle_relay.c`
     (`serve_common_discovery`) isn't being hit, or `route_decide` isn't routing
     target 0 → LOCAL_NS.
3. `python tools/control_cli/control_cli.py list-nodes` (auto-targets the dongle)
   - **Expect:** `no bonded nodes` on a fresh dongle, or one 14-byte record per
     bonded node (short-id, personality, online, rssi, hop, battery).

### App
4. Launch the app, connect to the dongle.
   - **Expect:** lands on **DongleLanding** (the node roster), titled "Remappr
     Dongle", NOT the keymap editor. Connect skips the §19 auth handshake +
     config load.
   - **Fail signal:** "not a Remappr device", or it opens the editor → the
     `kind === 'dongle'` branch (adapter detection / `App.tsx showEditor`) failed.
   - **Also:** an **un-reflashed** dongle (old firmware, DONGLE namespace only)
     should still connect via the `probeDongleFallback` LIST_NODES path.

## B. Remote pairing window — OPEN_PAIR_WINDOW (0x03)

1. Empty dongle, app on the DongleLanding empty state. Click **Open pairing
   window** (or CLI: `python tools/control_cli/control_cli.py pair-window`).
   - **Expect:** CLI prints `pairing window: open`; the dongle's blue LED lights;
     serial logs `Pairing window open (pipe N reserved)`.
   - **Fail signal:** `ERR_STATE` on a dongle that is NOT full → the
     `dongle_pair_window_set` path or the hub `pair_window` reservation failed.
2. Put a node into pairing mode within the window (default
   `CONFIG_REMAPPR_DONGLE_PAIR_WINDOW_MS`). After it bonds, **Refresh** the
   roster.
   - **Expect:** the node appears Online in the roster; serial shows the bond
     stored.
3. Fill all 7 pipes, then `pair-window` again.
   - **Expect:** `ERR_STATE` (CLI surfaces it; the app shows an error toast) —
     "all 7 bonds taken".
4. `python tools/control_cli/control_cli.py pair-window --close`
   - **Expect:** `pairing window: closed`; blue LED off.

## C. Forget a node — FORGET_NODE (0x04)

1. With ≥1 node bonded: in the roster, click the per-node **trash** button (or
   CLI: `python tools/control_cli/control_cli.py forget 0x<short_id>`).
   - **Expect:** CLI prints `forgot node 0x….`; the node leaves the roster
     (app re-lists); serial shows the pipe torn down. The freed pipe is now
     available to `pair-window`.
   - **Fail signal:** `ERR_ARG` for a short-id that IS in the roster → the
     `short_id → pipe` lookup or `remappr_hub_unbond` failed.
2. Power-cycle the dongle.
   - **Expect:** the forgotten node does **not** reappear — the persisted bond
     was deleted (`remappr_dongle_bonds_delete`), not just the in-RAM pipe. This
     is the stale-bond clear that unbricks a USB dongle whose NVS can't be
     chip-erased.
3. **Security check:** these verbs are intentionally unauthenticated (the dongle
   holds no §19 session) — they are gated by USB-local access = physical-button
   equivalence. Confirm there is no *remote/relayed* path to them (DONGLE-ns
   verbs are served only locally on target 0).

## D. Fast connect + multi-firmware HID

1. Time the dongle connect (app or repeated `--pid 0x0002 info`).
   - **Expect:** ≈ 400 ms (the legacy probe timeout) + a few ms, not ≈ 1.5 s. A
     directly-attached keyboard still connects instantly (it answers the legacy
     probe).
2. On the **desktop (Electron)** app, with a non-Remappr board also plugged in
   (any other firmware family):
   - **Expect:** the HID chooser lists the non-Remappr device too (match-any over
     every firmware family's filter), not just the Remappr device.
   - **Fail signal:** only Remappr devices appear → `hidDiscoveryAll()` /
     main-process match-any regressed.

## E. OTA over the dongle (deferred — SMP-gated)

Cluster-coordinated OTA (`subsys/remappr/ota`) is wired + proven in `cluster_sim`
(see `m11-ota-status`), but **app-triggered / over-the-air DFU is deliberately
not exposed**: it is unsafe until the mcumgr SMP receive path + signing keys land
(a node told to ENTER_DFU with no working SMP flow strands in MCUboot recovery
until cabled). Single-node user-initiated DFU is available today via the
`&bootloader` keymap verb. Revisit when SMP is built (roadmap P3).
