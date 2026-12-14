# Remappr firmware — improvement roadmap (post-refactor)

> **Status (2026-10-12).** This roadmap is mostly delivered:
>
> - **P1 re-pair** — done and proven on hardware (see `docs/design/node-repair-design.md`).
> - **P2 power/battery** — battery telemetry is done (BLE BAS `d08f6a3`, node
>   battery to the dongle `2d4a924`, real RSSI `34f2625`). `CONFIG_PM`/sleep and
>   interrupt-idle matrix scanning are still open.
> - **P3 OTA** — the OTA service runs in `cluster_node` (`51388d2`); the SMP
>   transport, signing keys and LED UX are still open.
> - **P4 diagnostics + tests** — done (`4e13d22` and the suites below).
> - **P5 app control** — the verbs below exist and the app uses them.
> - **P6 JSON→RMBC compiler** — exists in `remapprClientFirmware`
>   (`src/config/compilers/remappr/`) and emits every table the firmware
>   decodes. What is left is making every *device type* configurable, not just
>   `keyboard_node` (see the known gaps in [docs/README.md](../README.md#known-gaps)).
> - **P7 node-bus HIL** — done (below).

**Execution order (owner, 2026-06-26): P5 → P1 → P2 → P3 → P4 → P6 → P7.**
The labels P1–P6 are stable *feature IDs*; the order below is the order to build
them. **P5 (app control) goes first** so the remappr app becomes the cockpit for
driving the dongle/node/coproc while everything else is built — and an app that
can clear a dongle bond / trigger re-pair would have unblocked the exact bench
failure on 2026-06-26. P5-first surfaces the verbs that *already exist*
(info/list-nodes/push/diagnostics/get-layout); each later feature (P1 re-pair,
P2 battery…) then lands with its own verb + app view. The **JSON→RMBC compiler
(P6) stays last** — a large effort to cover *every* setting, best built
incrementally once the surrounding code is well-organized.

**Design stance (owner, 2026-06-26):** prefer the **general, comprehensive,
universal** design over the minimal point solution — roles, transports,
multi-host, every peripheral are first-class, because the goal *is* a single
universal firmware. The embedded reconciliation that makes this safe (and not
just "over-engineering"): be as general as you like in the **source**, and let
**Kconfig feature-gating + `-Wl,--gc-sections`** keep each *shipped image* lean —
generality the build doesn't use is stripped from the binary (verified: unused
codecs/verbs already GC out per image). So: generalize the source for the
universal vision; gate every feature behind config so unused generality costs
zero flash/RAM/power in a given build. The only hard ceiling is a single image's
MCU budget — keep general code clean and config-gated, not unconditionally
compiled.

**Key distinction (owner's framing):** "remappr app control" (P5) is the
incremental, verb-by-verb app integration that rides the **existing** RUCP
control protocol — pairing, host-switch, battery, diagnostics. It is *not* the
"JSON→RMBC compiler" (P6), which is the full config-blob pipeline that compiles
the app's JSON into the firmware's RMBC blob for *all* keymap/behavior/RGB/timing
settings. P5 controls and queries the device; P6 reprograms its whole config.

---

## P1 — Re-pair to a new dongle (lost / replaced dongle)

Full design: `docs/design/node-repair-design.md`.

**Requirement (owner, 2026-06-26):** a node stays bonded to **one** dongle, but
if that dongle is **lost or replaced**, the user can re-pair every device to a
**new** dongle with no hassle and **no debugger**. This is exactly the failure hit
at the bench: the DK + coproc would not pair to a freshly flashed dongle because
they held a stale bond and could only *resume*, never re-pair. (Multi-host bond
slots — keeping several dongles bonded at once — is an *optional future*
extension, NOT this requirement. Don't build it now.)

**Scope (single bond, re-pairable):**
- **Node 2.4G core** (`lib/radio_link`): `remappr_link_unpair()` — the missing
  `bonded → UNPAIRED + armed` transition (today there is none); the subsys glue
  also `settings_delete("remappr/dev/bond")`.
- **Triggers**: `&unpair` keymap behavior (new system verb beside
  `RBH_CLEARSTORAGE`) **and** a RUCP control verb for the app. The physical
  key-combo is the required **fallback** — the app cannot reach a node stuck on a
  dead dongle, since the radio path is exactly what's broken.
- **Pairing-mode state**: expose "pairing / paired" via `GET_DIAGNOSTICS` so the
  app can show it.
- **Dongle bond management**: RUCP verbs `LIST_BONDS` / `CLEAR_BOND <pipe>`
  (`remappr_dongle_bonds_delete()` exists at `app/dongle/src/bonds.c:110` with no
  remote trigger — this is what would have let the new dongle accept the devices
  on 2026-06-26).
- **Split-tier**: bond lives on the coproc → relay unpair over SPI link v2
  (`SPI_LINK_CMD_UNPAIR`). Single-chip nodes act locally.
- **BLE note**: the BLE path already supports host changes via `profile_mgr`
  (`ble.c`); P1 is primarily the **2.4G dongle** gap.

**Testable now:** unpair primitive, verbs, dongle bond verbs (native_sim via
`phy_mock`). **Bench-gated:** split-tier SPI relay + on-air re-pair.

---

## P2 — Power / battery (wireless viability)

**Why:** it is a *wireless* keyboard with **no power story**. `REMAPPR_CAP_BATTERY`
is a declared capability with **zero implementation** (`capabilities.h:51`); there
is no `CONFIG_PM`, no sleep states, no fuel gauge. The engine `tick()` also scans
128 positions every ~2.5 ms (the G3 DWT probe measured ~1% idle CPU on *that*
scan, not on combos).

**Scope:**
- Battery read (fuel-gauge or ADC divider) + telemetry: populate the 2.4G
  `list-nodes` battery field (rssi/hop fields already exist but read 0 — wire real
  values) and BLE BAS.
- `CONFIG_PM` + idle→sleep states for battery nodes.
- **Matrix interrupt-idle** (the old "G1", now unblockable — a matrix-wired nRF
  DK exists as of 2026-06-26). STM32 stays poll (shared EXTI).
- Gate `tick()`'s 128-position deadline scan on a "releases pending" counter
  (the concrete win the G3 probe surfaced).

**Built (2026-06-27, testable-now half):**
- ✅ tick-scan gating — `release_pending_count` on the engine; `tick()` /
  `debounce_tick()` skip the full `POSITIONS_MAX` scan while no release is
  deferred (idle = the common case). `lib/behavior`, +4 ztests.
- ✅ `lib/battery` — pure SoC curve (single-cell Li-ion OCV→%) + 4-byte
  telemetry codec; devicetree-selected read backend (fuel-gauge / ADC divider /
  none). `CONFIG_REMAPPR_BATTERY`, +9 ztests. Read backend is bench-gated.
- ✅ `list-nodes` battery byte — per-pipe `battery_soc` / `hop_count` / `rssi`
  on the hub + `remappr_hub_node_set_battery` / `_set_link` setters; node record
  13→14 B (`+u8 battery_soc`, 0xFF=unknown); `control_cli` parses it. +1 ztest.
- ✅ BLE BAS — `remappr_ble_set_battery()` push API (was pinned at 100 %).

**Remaining (bench-gated / app-glue):** node-side battery poller
(read→BAS→radio uplink); the node→dongle battery telemetry **radio frame**
(new REPORT type, drives `remappr_hub_node_set_battery`); rssi/hop population in
the radio glue; `CONFIG_PM` + sleep; matrix interrupt-idle; real battery on HW.

---

## P3 — Finish OTA (M11)

**Why:** field-updatable firmware is table stakes; today a fix needs a cable.

**Scope:** SMP transport + signing keys + the LED UX + real-ops wiring that
`lib/ota` / `subsys/remappr/ota` left open. See `docs/plans/remappr_firmware_architecture_plan.md` (§22) and
memory `m11-ota-status`. Largely host/key-gated.

---

## P4 — Diagnostics + test coverage

**Why:** observability is thin, and the paths that broke at the bench on
2026-06-26 (BLE, radio SPI glue) have no automated coverage.

**Scope:**
- ~~Extend `GET_DIAGNOSTICS` (`control.h:0x50`): link state, battery, uptime~~ —
  **DONE 2026-06-27 (`4e13d22`)**: diagnostics frame v2 (additive, 49→56 B) adds
  link_state + battery_soc + uptime_s (ext_flags validity byte, v1-compat decode);
  svc collect sources + keyboard_node link-state wiring; `control_cli diag`;
  codec + collect tests (23/23). Bond/slot table = DONGLE.LIST_NODES (already
  shipped). Error counters deferred — no counter sources exist yet.
- ~~native_sim coverage for the `radio_link_spi.c` split-tier glue~~ —
  **DONE 2026-06-28**: `tests/radio_link_spi` (15/15) drives the real downlink
  dispatch (`handle_frame`: version-negotiate/hold-down, credit accounting,
  LINK_CONNECTED/LOST, RESET_NOTIFY re-issue, the main→radio guard, telemetry
  no-ops) and the uplink flow path (INPUT drop-on-no-credit vs CTRL
  back-pressure, SEND_INPUT/SEND_CTRL framing, PAIR/UNPAIR verbs) via a
  spi-emul capture bus + a `CONFIG_ZTEST`-only seam in `radio_link_spi.c`. The
  SPI *codec* stays covered by `tests/spi_link` and the radio *core* by
  `phy_mock`; this fills the split-tier shim between them. Split-tier STM32
  board build confirms the seam is inert in shipping firmware.
- **DEFERRED to bench** — `ble.c` host coverage. native_sim has no BT
  controller, and ble.c's pure decision logic already lives in `lib/profile_slots`
  (unit-tested + fuzzed); the residue is "call the right `bt_*`/`bt_hids`/`bas`
  verb," which only a full BT-host fake (incl. iterable-section macros) could
  exercise — exactly the fragile mock the radio_link Kconfig comment chose to
  avoid. ble.c is validated on real BT hardware (M6 HOGP bench) instead.

---

## P5 — Remappr app control (incremental, on the existing RUCP)

**Why:** deliver app compatibility *without* waiting for the compiler. Each verb
is small and rides the protocol that already exists.

**Scope:** the app-facing control/telemetry surface — pairing-mode
activate/query, re-pair / host-switch, battery + link-quality display, the
expanded diagnostics. Most of the *firmware* side lands as P1–P4 add the verbs;
P5 is the deliberate "wire these to the app" milestone + any glue verbs. No
config-blob compilation here.

---

## P6 — JSON→RMBC compiler + full app config (LAST, incremental)

**Why last:** compiling the app's JSON into the RMBC blob to cover **all**
keymap/layer/behavior/RGB/timing settings is a large effort
([[config-json-pipeline]]); the firmware already consumes RMBC (DT is the
fallback), so the gap is entirely host-side tooling. Defer until the project is
well-organized so it can be built setting-by-setting incrementally rather than
in one big push.

**Scope:** app JSON → canonical (sibling `remapprClientFirmware/src/config`) →
new `remappr` compiler target → RMBC blob → firmware. Contract in
`docs/plans/remappr_firmware_architecture_plan.md` §44.

---

## P7 — HIL-validate + harden the node-to-node (USART/UART) interconnect

> **DONE + SUPERSEDED 2026-07-14.** P7 HIL is HW-proven and merged to main
> (PR #67 node-bus USART STM32↔STM32 join/sync/input + HID relay; shield
> PR #66). The remaining hardening work (roster sync, modifier/mouse
> forwarding, runtime role, failover) is re-scoped and expanded by
> `docs/plans/universal-node-system-plan.md` — see its phases N4a/N4b/N5. That
> plan supersedes this section for all node-system architecture.

**End of the roadmap** (owner: bug fixes + improvements first, then test/improve
node-to-node). The `node_bus` cluster interconnect (`app/cluster_node`,
`CONFIG_REMAPPR_NODE_BUS`, M4/M5) is a major universal-firmware pillar that has
**only ever run on native_sim** (native-pty-uart) + an nrf52840dk overlay —
never on real multi-USART silicon.

**Scope:**
- Add `app/cluster_node/boards/nucleo_u575zi_q.overlay` (+ `.conf`) mapping the
  `remappr,node-bus-port` ports to the STM32U575's USARTs (stock Zephyr board →
  build-feasible, just the overlay). The owner's custom STM32U575 board (multiple
  USARTs/SPI/I2C) is purpose-built for this; the Nucleo-U575ZI-Q is its proxy.
- Bring up + HIL-prove multi-node join / time-sync / routing / config-sync over a
  real wired link (today all native_sim-only).
- **Physical layer: USART (synchronous, clocked) is the priority for
  reliability; UART (asynchronous) is a supported fallback — same node_bus
  protocol on top, the transport is config-driven** (per the universal-config
  mandate: a node declares its interconnect peripheral in config/DT). Order of
  preference: **USART > UART**.

Build-side overlay work can start anytime; the HIL bring-up is the late
milestone. See [[universal-node-architecture]], `m4-node-bus-status`,
`m5-cluster-status`.

## Dongle improvements (grounded; map to P5/P1 + future)

The dongle exposes only 2 verbs today (`LIST_NODES`, `GET_NODE_INFO`,
`dongle_relay.c:34`) and is capped at **7 bonded nodes** (ESB pipes 1–7,
`radio_proto.h:53`). Concrete improvements, tagged by where they land:

**Bond + pairing control — do with P5/P1 (also fixes the 2026-06-26 bench fail):**
- `CLEAR_BOND <pipe|short_id>` + `CLEAR_ALL_BONDS` verbs.
  `remappr_dongle_bonds_delete()` exists (`bonds.c:110`) with **no remote
  trigger** — this is exactly what would have let the new dongle accept the
  devices that day.
- Pairing-control verbs: `OPEN_PAIRING_WINDOW` / `CLOSE` / `GET_PAIRING_STATE`
  so the app drives pairing (not just the physical button).
- Enrich `LIST_NODES`: online-vs-bonded, last-seen, personality, battery, RSSI.

**Security (real gaps):**
- **Bonds are stored plaintext** — `[device_type | LTK 16 B | short_id]` at
  `remappr/bond/<pipe>` (`bonds.c:25`); the code notes KMU/SAES wrapping is
  product-silicon glue, "not the nRF52840". Encrypt at rest (PSA-sealed on
  nRF52840; KMU/SAES on nRF54).
- Pairing hardening: TOFU is first-writer-wins — add a both-ends confirmation,
  optional passkey, and rate-limit the window.
- Extend the relay owner-guard posture to the dongle's own verbs (who may drive
  the dongle).

**Observability — feeds the P5 app device screen:**
- **Real RSSI / link quality** (hardcoded `0 = unknown (this phase)` at
  `hub_relay.c:281`), per-pipe last-seen, packet/CRC error counts, current
  hop-map/channel, pairing state, bond count → a dongle `GET_DIAGNOSTICS` verb.

**RF robustness:**
- Adaptive channel hopping + WiFi/BLE coexistence + bad-channel blocklist
  (hop-on-failure exists, §16).
- HID failsafe must neutralize held mouse buttons / consumer / system across all
  merged pipes on link loss, not just keys.

**Routing / capacity:**
- Keyboards OR-merge correctly (`hub.c:20`); audit that mouse deltas **sum** and
  consumer/system are last-wins across multiple nodes.
- The 7-node ceiling is an ESB-pipe limit; beyond it needs shared-pipe TDMA
  addressing (an F-class change).

**Nice-to-have:** dongle OTA over USB (today DFU/JLink only, ties to P3); LED
pairing/bonded/link states + an "identify" verb (blink one node's LED); multi-
fragment relay forwarding for large node replies.

## Future / parked (not in the build order yet)

### F1 — Multi-host: multiple dongles + multiple paired devices

The general form of P1, deliberately deferred until P1's single-dongle re-pair is
solid. Realizes the universal-firmware vision for connectivity:

- **Node side (2.4G + BLE):** keep **N bond slots** so a node can hold several
  dongles / BLE hosts at once and switch between them with `&host 1/2/3` (the
  commercial multi-host model). The BLE path already has `profile_mgr`
  (`ble.c`) — generalize it and bring 2.4G to parity behind one slot
  abstraction shared by both transports.
- **Multiple dongles connected:** several dongles on different hosts, each
  bonded to the same set of nodes; a node routes input to its active host.
- **BLE multi-device:** the same slot model over BLE (no dongle) — multiple
  computers paired, switchable.

Design it as one transport-agnostic "host/link slot" core so 2.4G-dongle and
BLE are two backends of the same multi-host machinery (universal firmware). Keep
it fully config-gated (a single-host build compiles to one slot, zero overhead).

### F2 — Per-node QoS: master-node priority + per-device polling rate

Future feature (owner, 2026-06-26). The dongle should schedule airtime
**per-node**, not one global cadence for everyone.

**Goals:**
- **Master node** — one node (e.g. the gaming keyboard) is designated the master
  and gets **bandwidth/latency priority**: its slots fire most often (ultra-low
  latency). Additional nodes get normal-cadence communication and must not
  degrade the master's latency.
- **Per-device polling rate** — a device declares its rate; the dongle serves
  **that device** at its rate and every **other** node at *its* rate (or the
  user-set rate). The dongle does **not** run a global high cadence just because
  one device supports it — high rate only for that device, normal for the rest.
  The principle (per-node rate, not global) is the point; the specific numbers
  are illustrative. **8 kHz / 4 kHz are nice-to-have examples, NOT a near-term
  requirement** — on the current nRF52840 ESB (2 Mbps) with the §16 per-flip
  re-init cost, ~1 kHz is the proven rate and a modest priority bump (≈2 kHz) is
  the realistic ceiling; true 8 kHz likely needs different radio silicon. Design
  the scheduler to be rate-agnostic so it scales when the hardware does.

**Why it fits the architecture:** the dongle already runs a **TDMA grid**
(`CONFIG_REMAPPR_RADIO_TDMA_*`) with a global per-personality cadence knob
(`kbd_every` — the "1 kHz keyboard slot" tuning). F2 generalizes that single
global cadence into a **per-node slot schedule**: the dongle becomes a scheduler
that assigns each pipe a slot rate/priority from the node's declared capability +
the user-set/config rate (universal-config mandate — rate & priority are config,
negotiated at pair time and stored with the bond).

**Constraints / open questions (the "limitations"):**
- Total airtime per beacon period is finite — the sum of all nodes' rates must
  fit. An 8 kHz device needs a slot every 125 µs, which dominates the schedule;
  the scheduler must admission-control (reject/clamp rates that don't fit) and
  protect the master's latency budget first.
- Each ESB PTX↔PRX flip is a full re-init (§16) — high rates may need the device
  on a held channel/slot rather than per-period hopping.
- Mixed-rate scheduling (8 kHz mouse + 1 kHz keyboard + others) is a real
  real-time scheduling problem; likely needs a weighted/priority slot allocator
  with the master pinned.
- USB side: the dongle's HID IN endpoints have their own polling intervals — an
  8 kHz device path must line up the radio slot rate with the USB report rate end
  to end.

Build as a per-node TDMA scheduler core (config-gated; a single-node / single-
rate build collapses to today's fixed grid, zero overhead).

**Latency model (does per-node scheduling add latency? No — it optimizes it):**

End-to-end input latency is three legs:

```
keypress → [scan/debounce] → [radio: wait-for-my-slot + tx + ack] → [USB: wait-for-HID-poll] → host
```

- The **scheduler decision** ("who transmits next slot") is a table lookup on the
  dongle — a few cycles, ~0 latency. Not where latency lives.
- The latency that matters is the **radio leg = wait-for-my-slot**, which is
  inherent to *any* radio TDMA (it exists today, scheduler or not): a node can
  only send in its slot, so worst-case wait ≈ one slot period.
- **Master node:** giving it slots *more often* **shrinks** its wait (e.g. a
  1 kHz slot → ~1 ms worst case; a 2 kHz slot → ~0.5 ms). Per-node scheduling
  *reduces* the master's latency — that is its whole purpose.
- **Other nodes:** they sit at *their* rate. A 1 kHz node has ~1 ms worst-case
  wait whether or not a master exists — that is the rate they're set to, not
  *added* latency.

So the mechanism is a latency **optimization for the master and neutral for the
rest** — *provided the airtime fits*. It only *adds* latency via:

1. **Airtime over-subscription** — total slots per period are finite; a fast
   master consumes shared airtime. Over-allocate and low-rate nodes wait longer.
   Fix = **admission control** (refuse/clamp rates that don't fit) + interleave so
   a low-rate node keeps a *guaranteed* slot and is never starved.
2. **ESB re-init wall** (this hardware) — a fast device can't afford a channel
   re-init every slot, so it needs a **held slot/channel**, not per-period
   hopping; forcing flips at high rate would add latency/loss.
3. **USB-leg mismatch** — a fast radio slot is wasted if the dongle's HID IN
   endpoint polls slower; the USB interval must match the radio rate **end to
   end** or USB becomes the bottleneck.

Net: per-node scheduling lowers the master's latency and leaves others at their
own rate; latency only grows from over-subscription, fighting the ESB re-init, or
a USB/radio rate mismatch — never from the scheduling lookup itself.

### F3 — (add future items here)

---

### Sequence at a glance

Build order: **P5 (app control) → P1 (re-pair to new dongle) → P2 (power/battery)
→ P3 (OTA) → P4 (diag/tests) → P6 (JSON→RMBC compiler) → P7 (node-bus
USART/UART HIL)**.

(P-numbers are feature IDs, not build order — see the top.)
