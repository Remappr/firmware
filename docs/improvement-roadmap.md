# Remappr firmware — improvement roadmap (post-refactor)

**Execution order (owner, 2026-06-26): P5 → P1 → P2 → P3 → P4 → P6.**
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

Full design: `docs/node-repair-design.md`.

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

**Testable now:** tick-scan gating, battery-frame decode. **Bench-gated:**
PM/sleep, interrupt-idle, real battery on hardware.

---

## P3 — Finish OTA (M11)

**Why:** field-updatable firmware is table stakes; today a fix needs a cable.

**Scope:** SMP transport + signing keys + the LED UX + real-ops wiring that
`lib/ota` / `subsys/remappr/ota` left open. See `docs/plan/part04.md` (§22) and
memory `m11-ota-status`. Largely host/key-gated.

---

## P4 — Diagnostics + test coverage

**Why:** observability is thin, and the paths that broke at the bench on
2026-06-26 (BLE, radio SPI glue) have no automated coverage.

**Scope:**
- Extend `GET_DIAGNOSTICS` (`control.h:0x50`): link state, bond/slot table,
  battery, uptime, error counters — the data the app's device screen needs.
- Add native_sim coverage for `ble.c` (bt-callback mock) and the radio_link SPI
  glue (spi_transceive mock). These are mostly host-testable.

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
`docs/plan/part08.md` §44.

---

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

### F2 — (add future items here)

---

### Sequence at a glance

Build order: **P5 (app control) → P1 (re-pair to new dongle) → P2 (power/battery)
→ P3 (OTA) → P4 (diag/tests) → P6 (JSON→RMBC compiler)**.

(P-numbers are feature IDs, not build order — see the top.)
