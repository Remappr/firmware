# Node re-pairing ("forget dongle" / pair to a new dongle) — design

Status: **IMPLEMENTED** and proven on hardware. Forget-dongle and re-pair
without a chip erase landed in `a3e7fcd` (2026-06-26); the dongle's remote
pair-window and forget-node verbs in `e52d7aa`; the node `UNPAIR_RADIO` control
verb and the dongle's `CLEAR_ALL_BONDS` in `30b8c12`; automatic re-pair when the
dongle forgets a node in `cf04faa`. The design below is kept as the record.
Authored after a bench session where a coproc bonded to one dongle could not
pair to a replacement dongle without a full `--chiperase`.

> **This is P1** in `docs/plans/improvement-roadmap.md`. The requirement (owner,
> 2026-06-26) is simple: a node stays bonded to **one** dongle, but if that dongle
> is **lost/replaced**, the user can re-pair to a new one with no hassle and no
> debugger. Single bond, re-pairable — exactly the design below. (Multi-host bond
> slots — keeping several dongles bonded and switching between them — is an
> *optional future* extension, NOT this requirement; don't build it now.)

## Problem

A 2.4 GHz node (single-chip node, or the radio coprocessor in a split tier)
pairs with a dongle exactly once (TOFU, §17), stores a bond, and thereafter only
**resumes** that session. There is no runtime path back to the unpaired state, so
moving a node to a **new** dongle (replacement, RMA, a second computer, a dongle
whose NVS was wiped) is impossible without a debugger (`nrfjprog --chiperase`).

Observed symptom: a bonded node sits flapping `Link state` `SEARCHING(1) ↔
SESSION(2)` against a new dongle — it finds the beacon and tries to resume, the
new dongle has no matching keys, resume fails, repeat. It never reaches
`UNPAIRED(0)`, so it never re-pairs.

### What exists today (verified)

- `enum remappr_link_state { UNPAIRED=0, SEARCHING, SESSION, LINKED }`
  (`lib/radio_link/include/remappr/radio_link.h`).
- `remappr_link_pair_start(link, arm)` sets `link->want_pair` but is gated on
  `state == UNPAIRED` (`lib/radio_link/link.c:77`) — a no-op while bonded.
- A node reaches `UNPAIRED` **only by booting with no stored bond**
  (`radio_link.c:337`: autopair arms iff `!ctx.found && CONFIG_REMAPPR_RADIO_AUTOPAIR`).
- Bond persists at settings key **`remappr/dev/bond`** (`radio_link.c:33`),
  saved by `settings_save_one()` (`:129`). Schema in `bond_codec.h`.
- `CLEAR_STORAGE` / `&cleareeprom` (`RBH_CLEARSTORAGE 0x87` →
  `REMAPPR_SYS_CLEAR_STORAGE`) wipes the **config store only**
  (`config_store_wipe`, `kb_sinks.c:147`) — it does **not** touch the bond.
- `remappr_link_pair_arm()` (the subsys glue posting `EVT_PAIR`) has **no caller**
  — nothing wires a button or verb to it.

**Gap:** no `unpair` primitive, and no user/app trigger for pairing.

## Design

Three pieces. The dongle side is already complete (its pairing button +
`CONFIG_REMAPPR_DONGLE_AUTO_PAIR` already open a TOFU window).

### 1. Core: a runtime unpair primitive (`lib/radio_link`)

```c
/* Forget the current bond and return to UNPAIRED, armed for a fresh pair.
 * No-op (returns 0) if already UNPAIRED. Pure: touches only link state. */
int remappr_link_unpair(struct remappr_link *link);
```

- Zero the in-RAM bond, set `state = REMAPPR_LINK_UNPAIRED`, `want_pair = true`
  (re-arm so the next beacon triggers a fresh pairing handshake).
- Reset the per-link session/crypto material so no stale keys linger.
- This is the missing `LINKED/SEARCHING/SESSION → UNPAIRED+armed` transition;
  unit-testable against `phy_mock` (no hardware).

Subsys glue (`subsys/remappr/radio_link/radio_link.c`): a new `EVT_UNPAIR` that
calls `remappr_link_unpair(&link)` **and** deletes the persisted bond:

```c
settings_delete(BOND_KEY);          /* "remappr/dev/bond" */
atomic_set(&self_short_id, 0);      /* clear the cross-thread snapshot */
```

Public glue entry `remappr_radio_unpair()` posts `EVT_UNPAIR` (mirrors the
existing `remappr_link_pair_arm()` → `EVT_PAIR` pattern at `radio_link.c:379`).

### 2. Triggers

Two, both additive and matching existing patterns.

**a) Keymap behavior `&unpair`** — a new system verb beside `RBH_CLEARSTORAGE`:
- `lib/behavior/include/remappr/behavior_table.h`: add `REMAPPR_SYS_UNPAIR` to the system-act
  enum.
- `include/dt-bindings/remappr/behavior.h`: `#define RBH_UNPAIR 0x88` (next free
  in the sugar band).
- `include/dt-bindings/remappr/keys.h`: `RK_SYS_UNPAIR`.
- `lib/keymap_parse/keymap_parse.c`: map the token (mirror the CLEAR_STORAGE
  case at `:298`).
- `dts/remappr/behavior-tokens.dtsi`: add the `&unpair` token node.
- `app/keyboard_node/src/kb_sinks.c`: in the system sink (`:147`), add
  `case REMAPPR_SYS_UNPAIR:` → call `remappr_radio_unpair()` (guarded by
  `CONFIG_REMAPPR_RADIO_LINK_SVC`; no-op / log on a wired-only node).

Name is deliberately **not** another firmware's token per the keymap-DSL
hard rule — `&unpair` is the Remappr name.

Typical binding: a hold-layer + a key, or a multi-key combo, so it is not hit by
accident (clearing a bond is destructive to the link).

**b) Control verb (RUCP)** — host app "re-pair this node":
- Add a system control op in the device/system namespace (mirror the §J device
  verbs in `control.c` / `sysverbs`), dispatching to `remappr_radio_unpair()`.
- Lets the companion app offer a "Pair to a new dongle" button.

### 3. Dongle — no change

Already opens a TOFU window on its pairing button and continuously under
`CONFIG_REMAPPR_DONGLE_AUTO_PAIR`. Once the node unpairs + arms, it pairs into a
free pipe. (Separate, smaller follow-up: a host verb to **clear a stale dongle
bond** by pipe — `remappr_dongle_bonds_delete()` already exists at
`app/dongle/src/bonds.c:110` but has no remote trigger; that is the dongle-side
analogue and would have unblocked the USB-dongle this session.)

## Split-tier nuance (the only HW-gated part)

In a split tier the bond lives on the **coprocessor**, not the core MCU
(`radio_link_spi.c:276`). So `&unpair` pressed on the STM32 core must relay an
unpair command to the coproc over **SPI link v2**:
- Add a `SPI_LINK_CMD_UNPAIR` opcode (`lib/spi_link/include/remappr/spi_link.h` + the host/dev
  shims in `radio_link_spi.c` / the coproc `spi_host.c`).
- Core side: the system sink, when `RADIO_LINK_SVC` is the SPI backend, sends the
  command instead of calling the local link.
- Coproc side: on receipt, call `remappr_radio_unpair()` locally.

Single-chip nodes (promicro) have the radio in-process → call directly, no relay.

## Tests

- `tests/radio_link` (native_sim, `phy_mock`): bond → `remappr_link_unpair()` →
  asserts state `UNPAIRED`, `want_pair`, short-id 0, and that a subsequent beacon
  drives a fresh pairing handshake (not a resume).
- `tests/config_blob` / keymap_parse: `&unpair` token decodes to
  `RBH_UNPAIR` / `SYS_UNPAIR`.
- Golden wire test if the control verb gets a fixed opcode.
- Split-tier SPI relay: build + byte-check on the coproc/STM32 images; on-air
  verify is bench-gated.

## Security

No new surface. Unpair is a **local, user/owner-initiated** action (a physical
combo on the device, or an authenticated control verb over the owner session).
The TOFU pairing window on the dongle remains the trust boundary. Unpair only
discards the node's own bond; it cannot affect another node or be driven by a
remote dongle.

## Effort / sequencing

1. Core `remappr_link_unpair` + `EVT_UNPAIR` glue + `settings_delete` + tests
   (pure native_sim, no HW). — smallest, highest value.
2. `&unpair` behavior verb wiring (enum/bindings/parser/dtsi/sink) + tests.
3. Control verb (host-app path).
4. Split-tier SPI relay command (HW-gated bench verify).

Steps 1–3 are fully firmware-testable and cover single-chip nodes end-to-end.
Step 4 adds the split tier and is the only piece needing the bench.
