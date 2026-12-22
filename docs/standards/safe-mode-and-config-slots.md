<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Safe mode + the config-slot model (§G, §14)

Implemented in Phase G: `lib/safe_mode/include/remappr/safe_mode.h` + `lib/safe_mode/` (pure
boot-attempt FSM), `lib/config_blob/include/remappr/safe_blob.h` + `lib/config_blob/safe_blob.c`
(compiled-in recovery keymap), `subsys/remappr/safe_mode/` (retained-RAM backend
+ safe-boot button), and the boot integration in
`subsys/remappr/boot/remappr_boot.c`. Every input node (keyboard, mouse,
joystick) gets it from the node runtime,
`app/remappr/src/node/node_safe_mode.c`, on by default where the board declares
a `safe-boot` button (`app/remappr/Kconfig.hw`). All gated behind `CONFIG_REMAPPR_SAFE_MODE`
/ `CONFIG_REMAPPR_SAFE_MODE_SVC` (default off); the legacy build is byte-identical
until opt-in.

## Intent

Boot resilience independent of config quality. A bad config pushed over USB —
invalid, over-budget, or one that crash-loops the device — must never brick a
node. A persisted boot-attempt counter trips the device into a **recovery
personality** after N un-confirmed boots (or immediately on a safe-boot button),
bringing up only `control_usb` + `config_store` plus a tiny built-in keymap, so a
host can always re-flash.

## The 5-slot vocabulary → 2-slot + built-ins

The design doc (§14) names five config slots. The device does **not** have five
flash regions; the five names are roles mapped onto the existing dual-slot
`config_store` plus two compiled-in blobs. No flash regions are added.

| Slot role | Backing (`enum remappr_config_slot_source`) | Notes |
|-----------|---------------------------------------------|-------|
| `FACTORY` | `BUILTIN` — compiled-in const blob | read-only default image |
| `SAFE`    | `BUILTIN` — `remappr_safe_blob()` | read-only recovery keymap |
| `ACTIVE`  | `STORE` — highest-version valid `config_store` slot | the live config |
| `STAGED`  | `NONE` — **reserved, unimplemented** | the inactive slot mid-write; `config_store` exposes no read-inactive accessor yet |
| `BACKUP`  | `NONE` — **reserved, unimplemented** | the prior active slot after a flip; same gap |

`remappr_safe_mode_slot_source()` is the pure mapper. STAGED/BACKUP stay reserved
until `config_store` gains a read-inactive / previous-good accessor; the existing
staging API (`stage_begin/write/commit` + `rollback`) already gives atomic
swaps, just not addressable historical reads.

## Boot-counter persistence: main-retained SRAM, not BKPSRAM

The counter lives in a small `__noinit` RAM region
(`subsys/remappr/safe_mode/retained_backend.c`), behind the pure FSM's injected
`{load, store}` seam. The C runtime does **not** clear `__noinit`, so the counter
survives a soft / watchdog / pin reset (the resets a crash-loop produces) but a
true power cycle leaves it as garbage — and the FSM treats a bad magic as a clean
start, so a power cycle clears it.

This is deliberately **main-retained SRAM, not STM32U5 VBAT-backed backup SRAM**:
BKPSRAM can survive a VDD-only power cycle (it is held by VBAT), which would make
a false-positive recovery *un-clearable* by the user simply powering the device
off and on. Uniform "power-cycle clears the trip" semantics across boards beat
the extra persistence. A future upgrade can back the seam with the Zephyr
`retention` subsystem (CRC + an explicit DT region) without touching the FSM.

## "Mark good" — what counts as a successful boot

The counter increments on every boot (`remappr_safe_mode_boot_begin`) and only
resets when the app calls `remappr_safe_mode_mark_good`. "Good" is defined as a
**delayed uptime milestone** (`CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS`, default
8000 ms), **not** "transports came up". Transports-up is too early: a config that
faults on the first keypress would already be marked good and never trip. A
config also marks good on a successful `config_store` commit (a host pushed a
known-good config — this is how a re-flash exits recovery); the device config
service does that for every image.

The counter and the mark-good belong together: `node_safe_mode.c` holds both, so
no node can count its normal restarts as failed boots.

Recovery is **sticky**: while in recovery the app does NOT auto-mark-good, so a
persistently bad config cannot clear its own trip. It clears only on a commit or
a power cycle.

## False-positive-recovery risk

The dominant risk is entering recovery when the config is fine:

- **Dirty power during boot** increments the counter without any config fault.
  Mitigated by a conservative threshold (`CONFIG_REMAPPR_SAFE_MODE_THRESHOLD`,
  default 3) and the mark-good reset.
- A trip must be **recoverable**: recovery boots run the safe blob (always
  stable), so they reach mark-good criteria and a commit can clear the trip; the
  device never digs itself deeper.
- `boot_begin` must be called **exactly once per boot** (a double call counts two
  attempts and halves the effective threshold). The single integration site in
  `remappr_boot.c` guarantees this; the contract is documented on the function.

## Wiring requirements (enforced)

- **`REMAPPR_SAFE_MODE_SVC` selects `REMAPPR_BOOT_SEQUENCE`.** The boot counter,
  the forced-recovery latch, and the RECOVERY verdict are all driven from the
  single integration site in `remappr_boot.c`. Without the unified boot path the
  readers (safe-blob load, `mark_good`) would compile but never fire, silently
  disabling the whole feature — so the Kconfig `select` makes the coupling
  unbreakable.
- **Recovery keeps the config store wired.** `load_stored_config()` initializes
  `config_store` *unconditionally*, before the recovery branch — even though
  recovery drives the engine from the safe blob, not the stored config. This is
  load-bearing: recovery's entire purpose is letting a host re-flash, and the
  control core's `WRITE_CONFIG_BEGIN/WRITE/COMMIT` path needs the store's backend
  wired. Skipping init in recovery would NULL-deref the backend on the host's
  first write — turning recovery into a dead end.
- **Recovery shares the keyboard emit surface.** `remappr_personality_can_emit`
  permits RECOVERY the keyboard/consumer/system/output/lighting/pointer kinds, and
  the keyboard_node output adapter (when `REMAPPR_PERSONALITY_ADAPTER` is on) is
  labeled with the boot-resolved personality — so the safe blob's letter keys and
  its bootloader (SYSTEM) verb route by design, not coincidence.

- **Each node says what recovery means for it.** `node_recovery()` is settled when
  a node's pipelines step starts. The keyboard then runs the safe blob; a mouse
  or joystick runs its built-in settings (native buttons, motion and axes) and
  reports the RECOVERY personality. Their USB control interface is up before the
  verdict, so the host always reaches them. A mouse's live tweaks do not run in
  recovery and stay in flash with the stored config.

## Notes / corrections carried from the audit

- The caps-aware validator is `remappr_caps_validate_blob`
  (`lib/capabilities/caps_blob_validate.c`), **not** the reversed
  `remappr_blob_validate_caps` an earlier plan recorded.
- `lib/config_store/config_store.c` stays **pure / structural-only**: it is
  board-agnostic (no board capabilities), so it does not run caps/budget
  validation. The boot layer owns caps gating (already at the CONFIG_VALIDATE
  phase) and the safe-mode verdict, where board capabilities are available.
- Budget is **not** checked at boot: `remappr_budget_check` needs a decoded
  keymap + the caller's pools, which the boot path never decodes. Budget stays
  enforced at the app's keymap-decode path, which falls back to the built-in
  keymap on `ERR_BUDGET`.
- Separate concern (not safe mode): a **user-config persistence toggle**
  (a remap persists to flash only if a toggle is on, else resets on reboot) is a
  future `config_store` flash-domain feature, distinct from the boot-counter.
