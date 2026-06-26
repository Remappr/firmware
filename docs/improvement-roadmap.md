# Remappr firmware — improvement roadmap (post-refactor)

Priority order set by the project owner 2026-06-26. Rationale: ship user-visible
connectivity/power/field-update value first on the **existing** protocol surface,
and defer the JSON→RMBC compiler to last — it is a large effort to cover *every*
setting and is best built incrementally once the surrounding code is
well-organized.

**Key distinction (owner's framing):** "remappr app control" (P5) is the
incremental, verb-by-verb app integration that rides the **existing** RUCP
control protocol — pairing, host-switch, battery, diagnostics. It is *not* the
"JSON→RMBC compiler" (P6), which is the full config-blob pipeline that compiles
the app's JSON into the firmware's RMBC blob for *all* keymap/behavior/RGB/timing
settings. P5 controls and queries the device; P6 reprograms its whole config.

---

## P1 — Multi-host bond slots + re-pair + dongle bond management

Supersedes `docs/node-repair-design.md` (the unpair-only plan becomes the
degenerate single-slot case of this).

**Why:** a node that can only resume one dongle forever is broken for a
replacement dongle *and* for a second computer. The proper model is multi-host
**bond slots** (keep N dongles bonded, switch with a key), like commercial
multi-host BLE keyboards — re-pairing is then just "overwrite slot 1".

**Scope:**
- **Node 2.4G core** (`lib/radio_link`): replace the single bond with a small
  bond-slot array; `remappr_link_unpair()` + a slot-switch entry; mirror the
  **BLE `profile_mgr`** pattern (`ble.c`) which already does multi-host — bring
  2.4G to parity.
- **Behaviors / verbs**: `&host 1/2/3` (switch active dongle) and `&unpair`
  (forget active slot, enter pairing) — new system verbs beside
  `RBH_CLEARSTORAGE`. App-triggered via RUCP **and** a physical key-combo
  fallback (the app cannot reach a node stuck on a dead dongle — the radio path
  is exactly what's broken).
- **Pairing-mode state**: expose "pairing / paired-to-slot-N" via
  `GET_DIAGNOSTICS` so the app can show it.
- **Dongle bond management**: RUCP verbs `LIST_BONDS` / `CLEAR_BOND <pipe>`
  (`remappr_dongle_bonds_delete()` exists at `app/dongle/src/bonds.c:110` with no
  remote trigger — this is what would have unblocked the USB dongle on
  2026-06-26).
- **Split-tier**: bond lives on the coproc → relay slot-switch/unpair over SPI
  link v2 (`SPI_LINK_CMD_*`). Single-chip nodes act locally.

**Testable now:** core slot logic, verbs, dongle bond verbs (native_sim via
`phy_mock`). **Bench-gated:** split-tier SPI relay + on-air slot switching.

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

### Sequence at a glance

`P1 (multi-host pairing) → P2 (power/battery) → P3 (OTA) → P4 (diag/tests) →
P5 (app control) → P6 (JSON→RMBC compiler)`
