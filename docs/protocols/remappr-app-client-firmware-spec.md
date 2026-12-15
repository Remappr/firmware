# Remappr App-Client Firmware Session Starter

> **Audience:** a developer starting work on the **remappr APP client** (the TypeScript side that produces config the firmware consumes) and/or the host control client.
> **Source of truth:** the firmware repo. Every claim below is grounded in a file path. Where a claim contradicts the architecture plan §44.3 table or a file's own header comment, **trust the code** — both the plan table and the `remappr` compiler's "thin slice" header comment are stale.
> **Date of inventory:** 2026-06-21. **Changed since (2026-10-12):**
> - Matrix press/release debounce, the engine press debounce and the matrix poll
>   period are now runtime, in the TBL_LAYER v2/v3 tail (`e4bfb1b`, `37673b9`,
>   `aae4fbf`; 0 keeps the devicetree default). The "gap" rows for them in §6–§7
>   and the "two new app-config asks" below are closed for debounce and poll
>   period; the runtime report-rate selector is still open.
> - Consumer/media and system-control keys have their own behaviors and USB
>   interfaces (`&consumer`, `&syscontrol`); the behavior enum has 40 kinds.
> - The `remappr` compiler in `remapprClientFirmware` emits every table the
>   firmware decodes, not a thin slice.
> - TBL_MOUSE, TBL_ENCODER, TBL_CLUSTER, TBL_LINK_PROFILE and TBL_AUTOCORRECT
>   were added after this inventory (`lib/config_blob/include/remappr/config_blob.h`).
>
> **Changed since (2026-11-13):**
> - New tables: TBL_JOYSTICK (28), TBL_SENSOR/TBL_PART (29), TBL_POWER (30),
>   TBL_DISPLAY (31) and TBL_SLIDER (32); see `lib/config_blob/include/remappr/config_blob.h`
>   and the design records in [design/](../design/). TBL_SLIDER closes the
>   "encoder/slider INPUT tables" gap for sliders.
> - The PART control namespace is frozen at v1: [part-wire-v1.md](part-wire-v1.md).
> - None of these is behind a capability bit yet; an older firmware skips
>   unknown tables silently.

---

## Behavior editing in 0.1.1

The historical inventory below predates per-image discovery. Use
`GET_BEHAVIORS` for the installed behavior IDs and required outputs, and
`GET_TABLE_LIMITS` for the pools and format versions available to this node.
Older readers skip unknown tables. A successful upload alone does not prove
that a device implements an editor's output.

### Alternate repeat (table 33, version 1)

The payload is a little-endian u16 count followed by exactly that many pairs
of u8 keyboard usages. Every usage must be nonzero and occur only once in the
whole table. Either member of a pair selects its partner. A usage with no
partner emits nothing. The engine retains the modifiers of the last key.

| Payload in hex | Result |
|---|---|
| Table omitted | Factory pairs for arrows, Page Up/Down, Home/End and Backspace/Delete |
| `00 00` | Explicitly disable all pairs |
| `01 00 04 05` | A selects B and B selects A, replacing all factory pairs |
| `02 00 04 05 06 04` | Invalid because A has two partners |

A build with `CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS=0` keeps the
factory-only behavior. Do not send table 33 to such an image, even empty.
Reset to defaults by omitting the table. A custom list consumes two bytes per
pair plus the count and ordinary table framing.

### Client definition directory (table 34, version 1)

Reserve table 34 for ordered client metadata that associates stable definition
IDs with lowered records. The engine uses ordinary behavior, sub-behavior and
macro records. It never executes the directory. Keep private macro steps and
cluster secrets out of metadata because it is readable. Include the directory
in the configuration byte budget. An editor that does not understand the
directory version cannot safely rewrite referenced indices.

## 1. Purpose & how to use this doc

This is the one document you open to answer: *"What can the firmware actually be configured to do, and what does the app have to produce to do it?"*

- **Section 6 is the catalog** — every configurable setting the firmware supports, grouped by domain, with type / range / scope / wire encoding / status.
- **Sections 2–5** give you the pipeline, repos, the control+auth transport, and the RMBC blob format you must emit.
- **Sections 7–9** make the build-time-vs-runtime split explicit, summarize DONE vs GAP, and give a concrete first-session task list.

**Status legend** used throughout:
- **done** — firmware accepts/handles it today (decoder + engine + tests). The app can target it now.
- **partial** — firmware handles it but with a caveat (a field not on the wire, a Kconfig gate, a scale mismatch, or app-side emitter exists but is incomplete).
- **gap** — not built somewhere load-bearing (no wire field, no decoder, no compiler emit, or no transport binding). Marked with the plan section.

**The single biggest fact:** the firmware **never parses JSON**. It decodes the **RMBC binary blob** and re-validates every reference (§21 final gate). The firmware decoder side is essentially **complete and tested on `native_sim`**. The blocking gap is almost always **app-side**: the production `remappr` TypeScript compiler target that emits RMBC bytes, plus the host control client (USB/BLE). See the config-json-pipeline / m12 / m13 memories.

---

## 2. Architecture & pipeline

```
  ┌────────────────────────────────────────────────────────────────────────────┐
  │  remappr APP  (TypeScript, sibling repo remapprClientFirmware)              │
  │                                                                            │
  │  surface JSON ──normalize.ts──► ConfigKeymap (canonical, types.ts)         │
  │  (ConfigKeymap)                       │                                     │
  │                                       ▼                                     │
  │              'remappr' compiler target (compilers/remappr/index.ts)         │
  │              - resolve keycode tokens → u16 HID usages (keycodes.ts)         │
  │              - lower CanonAction → behavior_type + tap/hold/flavor/flags     │
  │              - build TBL_* tables (blobWriter.ts)                            │
  │                                       │                                     │
  │                                       ▼                                     │
  │                     RMBC binary blob  (20B header + LE TLV tables + CRC32)   │
  └───────────────────────────────────────────┬────────────────────────────────┘
                                               │  control transport (§18/§19)
                       USB vendor-HID (0xFF52) │  or BLE GATT
                       sealed envelope (§19)    ▼
  ┌────────────────────────────────────────────────────────────────────────────┐
  │  FIRMWARE (this repo)                                                        │
  │   control dispatch  (subsys/remappr/control/control.c)                       │
  │     WRITE_CONFIG_BEGIN/CHUNK/VALIDATE/COMMIT  →  config_store (dual-slot)     │
  │                                       │ COMMIT activates                      │
  │                                       ▼                                       │
  │   remappr_blob_validate (CRC+framing) → typed decoders (lib/config_blob)      │
  │     keymap_decode / rgb_decode / personality_decode / action_decode          │
  │                          §21 re-validate every count + cross-ref              │
  │                                       ▼                                       │
  │   remappr_engine_set_keymap (lib/behavior/behavior.c)  → live behavior engine │
  └────────────────────────────────────────────────────────────────────────────┘
```

Key pipeline facts:
- The blob is **little-endian throughout**. Header = 20 bytes. Tables = `{u16 id, u16 version, u32 len, bytes}`. Unknown table ids are **skipped** (forward-compat §19). `min_reader_version > 1` is **refused** (`REMAPPR_BLOB_READER_VERSION = 1`, `lib/config_blob/include/remappr/config_blob.h`).
- Large blobs ride the protocol's own `WRITE_CONFIG_CHUNK` chunking, **not** MTU. Both transports use a **fixed 64-byte frame**.
- The compiler owns **CRC32**, **monotonic `config_version`**, and **all migration**. Firmware never migrates.

---

## 3. Repos & paths

### This firmware repo (`/home/wolffyx/Projects/remappr-ws/remappr-firmware`)
| Area | Path |
|---|---|
| RMBC container + table ids + error codes | `lib/config_blob/include/remappr/config_blob.h` |
| Blob container codec + CRC32 | `lib/config_blob/config_blob.c` |
| Keymap/behavior decoder (§21 gate) | `lib/config_blob/keymap_decode.c` |
| RGB / personality / action decoders | `lib/config_blob/{rgb_decode,personality_decode,action_decode}.c` |
| Dual-slot store | `lib/config_store/config_store.c`, `lib/config_store/include/remappr/config_store.h` |
| Behavior engine (apply_behavior) | `lib/behavior/behavior.c`, `lib/behavior/include/remappr/behavior.h` |
| Behavior record layout + enums | `lib/behavior/include/remappr/behavior_table.h` |
| Control protocol (verbs, framing) | `subsys/remappr/control/include/remappr/control.h`, `subsys/remappr/control/control.c` |
| Control auth (sealed envelope §19) | `lib/control_auth/include/remappr/control_auth.h`, `lib/control_auth/control_auth.c` |
| USB vendor-HID control binding | `subsys/remappr/control_usb/control_usb.c`, `subsys/remappr/control_usb/include/remappr/control_usb.h` |
| BLE GATT control binding | `subsys/remappr/ble/ble_control.c`, `subsys/remappr/ble/include/remappr/ble_control.h` |
| Device info / capabilities / diagnostics | `control.c` handlers; `include/remappr/{diagnostics,capabilities,role}.h` |
| RGB engine + service | `lib/ui/feedback/rgb/`, `subsys/remappr/ui/rgb_led/` |
| Mouse data path | `lib/mouse/`, `subsys/remappr/hid/mouse.c`, `lib/radio_proto/packet.c` |
| Profiles + OTA | `lib/profile_slots/`, `lib/ota/`, `subsys/remappr/ota/` |
| **Working reference host (Python)** | `tools/control_cli/control_auth_cli.py`, `tools/control_cli/control_cli.py` |
| Plan docs | `docs/plans/remappr_firmware_architecture_plan.md` (§22 OTA, §43 feature roadmap, §44 JSON↔blob contract) |

### Sibling TS repos
| Repo | Path | Role |
|---|---|---|
| `remapprClientFirmware` | `/run/media/wolffyx/Work/Projects/Typescript/Remappr/remapprClientFirmware/` | Canonical schema + `remappr` compiler target |
| ↳ canonical types | `src/config/types.ts` (`ConfigKeymap` at `types.ts:565`) | |
| ↳ compiler target | `src/config/compilers/remappr/{index.ts,blobWriter.ts}` | **lowerAction() already emits most of the catalog — its "thin slice" header comment is stale** |
| ↳ keycode resolver | `src/config/keycodes.ts` (`keyUsage()` `index.ts:71-90`) | |
| ↳ HID catalog | `src/catalog/hid-pages/{consumer,ac,al,media}.json` | resolves consumer/media tokens but blob has no page tag (§44.4 gap) |
| `remapprBuilder` | `/run/media/wolffyx/Work/Projects/Typescript/Remappr/remapprBuilder/` | React/Vite editor over surface JSON; not the compiler |
| Written client spec | `remapprClientFirmware/REMAPPR_FIRMWARE_CLIENT_SPEC.md` | |

---

## 4. Control transport + auth flow the app must implement

### 4.1 Framing (little-endian, `subsys/remappr/control/include/remappr/control.h`)
```
request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]            (REQ_HDR_LEN  = 4)
response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]  (RESP_HDR_LEN = 6)
```
**Status codes** (`control.h:119-130`): `OK=0, ERR_CMD=1, ERR_ARG=2, ERR_STATE=3, ERR_STORAGE=4, ERR_INVALID=5, ERR_VERSION=6, ERR_ACTIVATE=7, ERR_AUTH=8`.

**Demux the IN/Notify stream by byte 0:** control response = echoed cmd id `0x01..0x7F`; event = `0xE0`; sealed reply = `0xE1`.

### 4.2 Verb id map (`control.c`, `control.h`)
| Verb | Id | Mutating? | Notes |
|---|---|---|---|
| GET_DEVICE_INFO | 0x01 | no | 16B reply (see §6 Device-info) |
| GET_SCHEMA_VERSION | 0x02 | no | u16 = `REMAPPR_BLOB_READER_VERSION` (1) |
| GET_CAPABILITIES | 0x03 | no | u32 bitmask of *control* caps |
| WRITE_CONFIG_BEGIN | 0x10 | **yes** | open staging slot |
| WRITE_CONFIG_CHUNK | 0x11 | **yes** | append blob bytes — this is the chunking mechanism |
| VALIDATE_CONFIG | 0x12 | **yes** | CRC + structural validate |
| COMMIT_CONFIG | 0x13 | **yes** | commit + decode + `engine_set_keymap`; fail → ERR_ACTIVATE |
| ROLLBACK_CONFIG | 0x14 | **yes** | revert to prior active |
| READ_CONFIG_CHUNK | 0x15 | no | arg `u32 offset \| u16 want`; private macros redacted (§17) |
| GET_PROFILE_STATUS / SELECT / CLEAR | 0x20/0x21/0x22 | status read / **yes** / **yes** | gated by CAP_PROFILES |
| SET_RGB | 0x30 | **yes** | 5B arg `{effect,hue,sat,val,speed}` |
| SET_BASE_LAYER / GET_LAYER_STATE | 0x40 / 0x41 | **yes** / no | |
| GET_DIAGNOSTICS | 0x50 | no | gated `CONFIG_REMAPPR_DIAGNOSTICS`; 49B frame |
| CONTROL_AUTH_BEGIN / FINISH | 0x60 / 0x61 | handshake | gated `CONFIG_REMAPPR_CONTROL_AUTH` |

**Capability bits** (`GET_CAPABILITIES` u32, `control.h:100-111`): `CONFIG=1<<0` (always), `PROFILES=1<<1`, `RGB=1<<2`, `LAYERS=1<<3`, `DIAGNOSTICS=1<<4`, `AUTH=1<<5`. Probe these before issuing optional verbs (else ERR_CMD).

### 4.3 Auth flow (§19, `lib/control_auth/control_auth.c`, `tools/control_cli/control_auth_cli.py` is the proven reference)
Reads + the handshake are **plaintext**; **every mutating verb** (and any unknown opcode = default-deny) must arrive in a **sealed envelope** or you get ERR_AUTH.

1. **Identity:** app generates **once and persists** a static X25519 keypair. Its 32-byte public half is the bonded identity.
2. **BEGIN (0x60, plaintext):** device returns a fresh 32B ephemeral X25519 pubkey.
3. Compute `shared = X25519(host_priv, device_pub)`; `salt = device_pub || host_pub` (64B); `key = HKDF-SHA256(ikm=shared, salt=salt, info="remappr-ctrl-auth session v1", L=16)`. The info string is frozen — changing it breaks the protocol.
4. **FINISH (0x61, plaintext, arg = 32B host_pub):** drives bond policy — ENFORCE (must equal stored bond) / TOFU (first-contact, presence-gated) / DENY (fail-closed). ERR_AUTH = a *different* host is already bonded → needs physical rebind.
5. **Seal each mutating verb:** inner plaintext frame = `[cmd|seq|arglen_le16|args]`; `nonce = dir(0)||ctr_le32||8×00`; `aad = ctr_le32`; AES-128-CCM tag 16. Wire = `0xE1 || ctr_le32 || ciphertext(incl tag)`. Counter **starts at 0** after FINISH and **strictly increases**.
6. **Reply:** `0xE1 || ctr_le32 || ciphertext` (open with `dir=1`). A short untagged plaintext frame with status ERR_AUTH = open failed.

**Gotchas the app must respect:**
- **USB only:** pad the sealed *inner plaintext* to `SEAL_PLAIN = 43` bytes so ciphertext fills the fixed 64B report. Without the pad → AEAD over padding → ERR_AUTH.
- **STM32U5 flash alignment:** blob and each write chunk must be a multiple of **16 bytes** (quadword). Blob header length makes firmware ignore trailing pad.
- **Single active control connection** (BLE first-writer owns); a handshake from a second transport while a session is active → ERR_AUTH (owner guard).
- **Rebind requires physical presence only** (safe-boot button at power-on opens a window, `CONFIG_REMAPPR_CONTROL_BIND_WINDOW_MS` default 30000) — there is no remote rebind.

### 4.4 Transport bindings
- **USB vendor-HID:** usage pair `0xFF52:0x52`, 64B IN + 64B OUT report, no report id, report-id-0 prefix byte on write. Driverless (hidraw/WebHID). HW-PROVEN end-to-end on STM32U5A5 (memory hil-control-auth-stm32) on the earlier `0xFF00` page.
  - **Identity Feature report** (no report id, read only): `"RMPR"` | proto major | proto minor | fields length | type-length-value fields | CRC-16/Kermit (`lib/identity`, `wire_constants.h` `REMAPPR_WIRE_ID_*`). Hosts find a device by the usage pair plus a valid identity, on any VID, and write nothing before that.
  - **Dongle nodes:** a dongle (`CONFIG_REMAPPR_IDENTITY_NODES`, 7 by default on dongle images, 0 elsewhere) repeats field `0x09` once per bonded node whose UID it knows: uid (8 B) | personality | state (bit 0 online, bit 1 secured). The dongle reads each node's UID itself with a relayed `GET_IDENTITY` once the node is secured, and keeps it beside the bond. A dongle's report is up to 140 B, so hosts read up to 256 B (usb-ids plan §12.6).
  - **VID/PID** belong to the board maker; `0x1209` with per-kind PIDs are dev defaults. Beta images on the legacy `0xFF00:0x01` interface are accepted on VID `0x1209` only, until beta exit.
- **BLE GATT:** svc `52454d50-5200-4354-4c00-000000000001`; control char `…0002` (Write+WriteNoRsp+Notify, WRITE_ENCRYPT); event char `…0003` (Notify). Needs ATT MTU ≥ 67. Code-complete + hardened; **HIL pending**.

### 4.5 Transport GAPs
- **OTA is NOT a control verb** — it is mcumgr SMP tunneled over the same vendor-HID transport (architecture plan §22), and that SMP binding + signing keys are unbuilt.
- **Dongle 2.4 GHz control relay is stubbed** ("Control fragment dropped — no bridge yet").
- **The entire app/host TS client is greenfield** (only the Python CLI reference exists).

---

## 5. RMBC blob wire format

`lib/config_blob/include/remappr/config_blob.h` + `lib/config_blob/config_blob.c`. Mirror it **byte-for-byte**; the firmware decoder is the contract and `tests/config_blob` holds golden fixtures.

### 5.1 Header (20 bytes, LE)
| Field | Bytes | Type | Notes |
|---|---|---|---|
| magic | [0..4) | u32 | `0x43424D52` ("RMBC"); mismatch → ERR_MAGIC |
| schema_version | [4..6) | u16 | informational, not enforced |
| min_reader_version | [6..8) | u16 | `>1` → ERR_READER_VER |
| config_version | [8..12) | u32 | **monotonic**; commit rejects ≤ active (ERR_VERSION) |
| body_len | [12..16) | u32 | bytes of tables after header |
| crc32 | [16..20) | u32 | over **body only** |

**CRC32:** IEEE 802.3 reflected, poly `0xEDB88320`, init `0xFFFFFFFF`, final bitwise-NOT, over the body bytes (`config_blob.c:28-41`).

### 5.2 Table frame (8 bytes, LE)
`u16 id | u16 version | u32 len | payload[len]`. Frame must stay inside body (ERR_TABLE_FRAME). Unknown ids skipped.

### 5.3 Table id catalog
| Id | Table | Status | Decoder |
|---|---|---|---|
| 1 | LAYER (**required**) | done | dims + timing defaults |
| 2 | LAYOUT | gap | no decoder (build-time/image; likely never runtime) |
| 3 | BINDING (**required**) | done | layer-major u16 cell→behavior index |
| 4 | BEHAVIOR (**required**) | done | 16B records |
| 5 | COMBO | done | |
| 6 | MACRO | done | v1 & v2 (v2 = §17 private flag) |
| 7 | RGB | done | per-key static color map |
| 8 | MOUSE | gap | id reserved, no decoder |
| 9 | PROFILE | gap | id reserved, no decoder |
| 10 | ALIAS | gap | id reserved, no decoder |
| 11 | SECURITY | gap | id reserved, no decoder |
| 12 | SUBS | done | same framing as BEHAVIOR |
| 13 | CONDITIONAL | done | tri-layer |
| 14 | KEY_OVERRIDE | done | |
| 15 | LEADER | done | |
| 16 | PERSONALITY | done | §29 Phase D |
| 17 | ACTION_BINDING | done | §F additive path (pointer/consumer) |

### 5.4 The BEHAVIOR / SUBS record (16 bytes, fixed) — the load-bearing layout
| Offset | Field | Notes |
|---|---|---|
| [0] | type | `enum remappr_behavior_type` **0..36** (was 0..21; 22..36 added 2026-06-24, §6.2) |
| [1] | flavor | `enum remappr_th_flavor` 0..3 |
| [2] | flags | bit0 RETRO_TAP, bit1 HOLD_WHILE_UNDECIDED, bit2 MORPH_SUPPRESS_MODS |
| [3] | sub_count | composites; MOD_MORPH=2, TAP_DANCE=N |
| [4..5] | tap (u16) | type-dependent: HID usage / macro index / action / window-ms |
| [6..7] | hold (u16) | type-dependent: mod mask / layer / mouse code / profile |
| [8..9] | tapping_term_ms (u16) | 0 → keymap default |
| [10..11] | quick_tap_ms (u16) | per-behavior **only** (no global field) |
| [12..13] | require_prior_idle_ms (u16) | per-behavior only |
| [14..15] | sub_index (u16) | index into SUBS pool |

> **Note:** the old `tools/config_compiler` prototype (removed 2026-11) wrote pad+reserved at `[3]` and `[14..15]` instead of `sub_count`/`sub_index`, so it could not emit composite behaviors.
>
> **LIGHTING overloads timing fields as HSV:** for a LIGHTING cell the encoder must pack `hue → tapping_term_ms`, `sat → quick_tap_ms`, `val → require_prior_idle_ms` (`behavior.c:1119-1131`).

### 5.5 HID usage encoding
At the **cell level** a HID usage is a single u16 in `tap`/`hold`, but valid values are **8-bit keyboard-page usages** `0x04..0xE7`; modifier usages `0xE0..0xE7` map to mod bits. **There is no usage-page byte** — everything is implicitly the keyboard/keypad page. The only (page,usage)-style tuple is **TBL_ACTION_BINDING** (`kind+code+arg0+arg1`), the separate additive path. Consumer/media/system keys are a §44.4 GAP on the BH_KEY path.

### 5.6 Dual-slot storage (`lib/config_store/config_store.c`)
Two equal flash slots (`config_a`/`config_b`). Stage full blob into inactive slot → validate → commit flips active to the valid slot with the higher monotonic `config_version`. Power-loss safe (only inactive slot ever written). Maps onto WRITE_CONFIG_BEGIN/CHUNK/VALIDATE/COMMIT/ROLLBACK.

---

## 6. THE FULL CONFIGURABLE-SETTINGS CATALOG

Scope key: **runtime-blob** = in the RMBC blob the app emits • **control** = a control verb / auth-transport setting • **build-time** = baked into firmware image (devicetree/Kconfig), not app-pushable • **informational** = a fact the app reads/observes, not configures.

### 6.1 Keymap structure & layers

| Setting | Type | Range/Values | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|---|
| layers cell grid | cells array | num_layers u8 1..255 (engine stack depth 8); num_positions u16 1..65535 (engine default 128) | runtime-blob | TBL_BINDING (id 3): (num_layers*num_positions)×u16, **layer-major** `cell[layer*num_positions+pos]` | done | `keymap_decode.c:647-665`; each idx < num_behaviors. App must reject `bindings.length != num_positions` per layer (§44.7) |
| layer dims + defaults | LAYER payload (8B) | u16 num_layers, u16 num_positions, u16 default_tapping_term_ms, u16 release_debounce_ms | runtime-blob | TBL_LAYER (id 1) | done | The **only** place global timing/input-tuning lives on the wire (`keymap_decode.c:588-591`) |

### 6.2 Base behavior types (`lib/behavior/include/remappr/behavior_table.h`, `lib/behavior/behavior.c`)
All carried as a BEHAVIOR record (16B). **All 37 types (0..36) are firmware-complete** — the §44.3 plan table marking several as ⛔ is stale. Types **22..36 were added 2026-06-24** (the keymap-dsl §5.2 build-out, P4e–P4l); each is selectable from the blob by its `type` value through the generic 16B decoder (no per-type allow-list). For the callback-backed ones (`to_saved`, `unicode`, `autocorrect`, `peripheral`) the host-visible effect requires the node to have wired the matching engine sink — on `keyboard_node` those sinks currently **log** (stub) and the real driver is app-side / HW-gated (see the sink note after the tables).

| Setting | type | Encoding (record fields) | Status | Notes |
|---|---|---|---|---|
| none | 0 | type only | done | no-op, stops fall-through |
| transparent | 1 | type only | done | defers to layer below |
| key_press {key} | 2 | tap=usage | done | bare usage; mod usages route via REMAPPR_USAGE_IS_MOD |
| **key_mods {key, mods}** (e.g. Ctrl+C) | 22 | tap=usage, hold=mod mask | **done** | NEW 2026-06-24 (`BH_KEY_MODS`) — emits mods+key in one report, both released together. **Closes the §44.3 "key+mods on BH_KEY" gap**; the app can now emit a one-slot chord directly instead of lowering to a macro |
| mod_tap | 3 | tap=usage, hold=mod mask, flavor, timing | done | tap-hold decision |
| layer_tap | 4 | tap=usage, hold=layer | done | |
| momentary (MO) | 5 | hold=layer | done | |
| to (TO) | 6 | hold=layer | done | also via SET_BASE_LAYER verb |
| toggle_layer (TG) | 12 | hold=layer | done | doc stale |
| sticky_mod | 7 | hold=mod mask | done | one-shot mods |
| sticky_layer | 8 | hold=layer | done | one-shot layer |
| caps_word | 15 | type only | done | doc stale |
| key_toggle | 13 | tap=usage | done | doc stale |
| key_repeat | 14 | type only | done | doc stale; repeat key |
| mod_morph | 9 | hold=trigger mods, sub_index/sub_count, flag MORPH_SUPPRESS_MODS | done | sub[0]=unmorphed, sub[1]=morphed; powers grave-esc/space-cadet |
| tap_dance | 10 | sub_index/sub_count, tapping_term_ms | done | tap count clamps to last sub |
| macro | 11 | tap=macro index | done | doc stale; see §6.4 |
| auto_shift | 20 | tap=usage, hold=mod mask | done | shares tap-hold path; pair with TAP_PREFERRED |
| leader | 21 | tap=per-key window ms | done | see TBL_LEADER §6.4 |
| system | 16 | tap: 0=RESET,1=BOOTLOADER,2=SOFT_OFF | done | fires system_cb; doc stale |
| output (BT profile) | 18 | tap: 0=USB,1=BLE,2=TOGGLE,3=NONE,4=BT_CLEAR,5=BT_NEXT,6=BT_PREV,7=BT_DISCONNECT; hold=profile/0xFF | done | doc stale |
| lighting | 19 | tap=action 0..15, hold=target 0..2; **hsv overloaded into timing fields** | done | doc stale; see §6.5 scale note |
| mouse | 17 | tap=op **0..3** (KEY/MOVE/SCROLL/DRAGSCROLL), hold=code | done (engine); **gap** (binding+sink) | see §6.6; DRAGSCROLL added 2026-06-24 |
| alt_repeat | 23 | type only | done | NEW; emits the directional opposite of the last key (L↔R, U↔D, PgUp↔PgDn, Home↔End, Bksp↔Del) |
| layer_mod | 24 | hold=layer, **tap=mod mask** | done | NEW; momentary layer + held mods, both released on key-up |
| layer_tap_toggle | 25 | hold=layer | done | NEW; hold past term = momentary layer, tap = toggle it (tap-count is 1) |
| layer_lock | 26 | type only | done | NEW; pins the current top layer until re-pressed |
| to_saved | 27 | hold=layer | done (dispatch) | NEW; sets base layer like `to` + fires the base-persist sink so the node can store it across reboot |
| gui_lock | 28 | tap=lock action (0 OFF / 1 ON / 2 TOGGLE) | done | NEW; masks LGUI\|RGUI out of the report (gaming) |
| secure | 29 | tap=lock action | done | NEW; swallows all key input until unlocked (re-press a `secure` cell to unlock) |
| tune_term | 30 | tap=ms (0 → keymap default) | done | NEW; runtime override of the tap/hold term |
| unicode | 31 | tap=BMP codepoint (≤0xFFFF) | done (dispatch) | NEW; fires the unicode sink — the node emits it per the host input method (astral plane is a future ext) |
| autocorrect | 32 | tap=lock action | done (dispatch) | NEW; toggles the engine autocorrect flag + fires the autocorrect sink (the corrector dictionary itself is deferred) |
| auto_layer | 33 | hold=layer | done | NEW; toggles the auto mouse-layer — the node calls `remappr_engine_pointer_active()` on pointer motion to push it, tick pops after idle |
| macro_record | 34 | tap=dynamic-macro slot | done | NEW; toggles recording emitted key usages into a slot (a keystroke recorder; mods/timing not captured) |
| macro_play | 35 | tap=dynamic-macro slot | done | NEW; replays a recorded slot |
| peripheral | 36 | tap=kind, hold=code | done (dispatch) | NEW; the §5.2-J device verbs (encoder/dipswitch/haptic/audio/joystick/midi/steno/sequencer/wpm/rawhid) all carry this type with a fixed `kind`; fires the peripheral sink — the device driver is app-side / HW-gated |

**Tap-hold modifiers** (apply to mod_tap/layer_tap/auto_shift):
| Setting | Encoding | Status |
|---|---|---|
| flavor | record [1]: 0=HOLD_PREFERRED,1=BALANCED,2=TAP_PREFERRED,3=TAP_UNLESS_INTR | done |
| retro_tap / hold_while_undecided / morph_suppress_mods | record [2] bitmask | done |
| tapping_term_ms (per-cell) | record [8..9] | done |
| quick_tap_ms (per-cell) | record [10..11] | **partial** — no global wire default; expand per-cell |
| require_prior_idle_ms | record [12..13] | done |
| **trigger_positions** (positional hold) | none — decoder hardcodes NULL/0 | **gap** §44.3 note² |
| **holdTriggerOnRelease** | none — no wire field AND no engine flag bit | **gap** §44.3 note² |

**Argument enums the encoder needs for types 22..36** (all little-endian u16 in `tap`/`hold`):
- **lock action** (`gui_lock`/`secure`/`autocorrect` `tap`): `0` OFF · `1` ON · `2` TOGGLE.
- **system action** (`system` `tap`) extended 2026-06-24: `0` RESET · `1` BOOTLOADER · `2` SOFT_OFF · `3` EXT_POWER_TOGGLE · `4` CLEAR_STORAGE · `5` DEBUG_TOGGLE · `6` NKRO_TOGGLE · `7` SWAP_KEYS (action.c SYSTEM bound is now ≤7).
- **lighting target** (`lighting` `hold`) extended: `0` UNDERGLOW · `1` BACKLIGHT · `2` PER_KEY · `3` INDICATOR.
- **mouse op** (`mouse` `tap`) extended: `0` KEY · `1` MOVE · `2` SCROLL · `3` DRAGSCROLL.
- **peripheral kind** (`peripheral` `tap`): `0` ENCODER · `1` DIPSWITCH · `2` HAPTIC · `3` AUDIO · `4` JOYSTICK · `5` MIDI · `6` STENO · `7` SEQUENCER · `8` WPM · `9` RAWHID; the verb's argument is in `hold`.
- **dynamic-macro slot** (`macro_record`/`macro_play` `tap`): `0..REMAPPR_BEHAVIOR_DYNMACRO_SLOTS-1` (default 2 slots).

**Host-side sinks (NOT on the wire — node-firmware concerns the app should know fire):** `to_saved`→base-persist, `unicode`→unicode, `autocorrect`→autocorrect-state, `peripheral`→peripheral; plus the pre-existing system/mouse/output/lighting sinks. On `keyboard_node` the four new sinks currently `LOG_INF` only (the real platform op / driver / OS-unicode-sequence / dictionary is app-side or HW-gated). `auto_layer` additionally needs the node to call `remappr_engine_pointer_active()` on pointer motion. So an app can author all of these into a blob today; whether a given node *acts* on them depends on that node's wiring.

**Two DT/JSON-only conveniences that DO NOT appear on the wire as new opcodes:**
- The keymap-dsl **sugar tokens** (`&mousebtn/&backlight/&softoff/&dragscroll/&extpower/&haptic/…`) are parse-only **pseudo-RBH values in a `≥0x80` band** that the devicetree/JSON front-end lowers to a canonical `type` (e.g. `&backlight`→`lighting` target=BACKLIGHT, `&haptic`→`peripheral` kind=HAPTIC). **The RMBC blob carries only the real `type` 0..36** — the app emits the lowered behavior, never a `≥0x80` value.
- **`&type "string"`** lowers to a normal **MACRO** (TBL_MACRO of per-glyph TAP steps); the blob has no "type-string" opcode. The firmware exposes `remappr_string_to_steps()` for the DT path; the TS compiler should do the same ASCII→steps expansion.

### 6.3 Global timing-defaults nuance (vs the prompt's assumption)
| "Global default" | Reality | Status |
|---|---|---|
| tappingTermMs | **IS** a global wire field (TBL_LAYER `default_tapping_term_ms`) + per-cell override | done |
| quickTapMs | per-behavior **only** — no global wire field | partial — compiler must stamp onto each tap-hold record |
| comboTimeoutMs | per-combo **only** — no global wire field | partial — compiler must stamp onto each combo |
| release_debounce_ms | global (TBL_LAYER) | done |
| press_debounce_ms | engine struct exists; **not** in 8-byte LAYER header | **gap** — needs LAYER header extension |

### 6.4 Composite tables (`lib/config_blob/keymap_decode.c`)

| Setting | Table | Wire encoding | Status | Notes |
|---|---|---|---|---|
| combos[] | TBL_COMBO (id 5) | u16 count; per combo: u16 num_positions, u16 timeout_ms, u8 layer (0xFF=any), u8 _pad, u16 output_behavior_index, num_positions×u16 position | done | output idx < num_behaviors; pos < num_positions |
| subs[] | TBL_SUBS (id 12) | identical 16B framing to BEHAVIOR | done | shared pool for mod_morph/tap_dance; subs may be macros |
| macros[] | TBL_MACRO (id 6, v1 & v2) | u16 count; per macro v1`{u16 num_steps}` / v2`{u16 num_steps,u8 flags,u8 _rsv}`; then steps `{u8 op,u8 _pad,u16 arg}` | done | op: TAP/PRESS/RELEASE/WAIT; arg=usage or delay-ms |
| macro PRIVATE flag (§17) | TBL_MACRO v2, header flags bit0 | write-only; step bytes zeroed on read-back | **partial** — firmware done + HW-proven; **app does not SET the flag yet** |
| conditionalLayers[] | TBL_CONDITIONAL (id 13) | u16 count; per cond u8 num_if (≥1), u8 then_layer, num_if×u8 if_layer | done | tri-layer; doc stale |
| key_overrides[] | TBL_KEY_OVERRIDE (id 14) | u16 count; 8B recs `{trigger,trigger_mods,negative_mods,suppressed_mods,replacement,replacement_mods,u16 layers}` | done | app TS emit **not done** |
| leaders[] | TBL_LEADER (id 15) | u16 count; per seq u8 num_usages (1..5), u8 _pad, u16 output_behavior_index, num_usages×u8 usage | done | app TS emit **not done** |
| mod_morph keepMods | flag-only (all-or-nothing) | flags [2] bit2 | **partial** — no per-mod suppress_mask (§44.2 footnote¹) |
| parametrized macros / tap_time / pause_for_release | — | — | **gap** — diagnostics-only (§44.3) |

### 6.5 RGB / lighting (three distinct surfaces — do not conflate)

| Setting | Type | Range | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|---|
| effect | u8 enum | 0 OFF,1 SOLID,2 BREATHING,3 RAINBOW,4 CYCLE,5 GRADIENT (frozen 6) | control | RGB_SYNC byte0 / SET_RGB byte0 | done | `lib/ui/include/remappr/rgb.h` |
| hue / sat / val | u8 ×3 | 0..255 each (8-bit, **not degrees**) | control | RGB_SYNC[1..3] / SET_RGB[1..3] | done | **scale mismatch** with BH_LIGHTING (0..360 / 0..100) |
| speed | u8 | 0=slow..255=fast | control | RGB_SYNC[4] / SET_RGB[4] | done | |
| epoch_ms | u32 | cluster clock | control | RGB_SYNC[5..8] only; **firmware stamps**, app never sends | done | preserved across same-effect nudges |
| SET_RGB verb | control verb 0x30 | 5B `{effect,hue,sat,val,speed}` | control | §18 control | **partial** — handler done; app→node vendor-HID glue HIL-gated |
| per-key mode | u8 | 0 DISABLED,1 PER_KEY | runtime-blob | TBL_RGB byte0 | done | |
| per-key flags | u8 | bit0 PER_LAYER | runtime-blob | TBL_RGB byte1 | done | |
| per-key num_layers / num_positions | u8 / u16 | ≥1 / = keys.length | runtime-blob | TBL_RGB byte2 / bytes[4..5] | done | |
| per-key colors[] | RGB888 cells | num_layers*num_positions × 3B, row-major `[layer][pos]` | runtime-blob | TBL_RGB from offset 8 | done | |
| BH_LIGHTING action/target | behavior | action 0..15, **target 0..3** (UNDERGLOW/BACKLIGHT/PER_KEY/INDICATOR); hue 0..360, sat/val 0..100 | runtime-blob | BEHAVIOR tap/hold + hsv in timing fields | **gap** (app side) | engine done (INDICATOR target added 2026-06-24, backs `&indicator`/`&backlight`/`&ledmatrix`); no app→RGB glue, no TS emit beyond encoding |
| **`remappr` TS → TBL_RGB encoder** | app encoder | — | runtime-blob | would emit TBL_RGB | **gap** | §44 — firmware decode done, app encode greenfield |
| WS2812 chain-length / color-mapping / SPI / data pin | DT | board-specific | build-time | devicetree overlay | done | bounds the per-key table size; never in blob |
| `CONFIG_REMAPPR_RGB_LED_MAX` / `_FRAME_MS` | Kconfig | 64 (1..1024) / 33ms (5..1000) | build-time | Kconfig | done | |

### 6.6 Mouse / pointer (`lib/mouse/`, `lib/radio_proto/packet.c`)
The **data path** is firmware-complete (built-in personality, not app-tunable). **Mouse-key behaviors** are a GAP at both ends.

| Setting | Type | Range | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|---|
| report buttons | u8 bitmap | bit N = button N+1 (8 buttons) | informational | 7B report byte0 (USB HID == radio) | done | not app-configurable |
| report dx / dy | int16 | -32767..32767 | informational | report [1..2],[3..4] LE | done | 16-bit deltas (§15) |
| report wheel / hwheel | int8 | -127..127 | informational | report [5],[6] | done | hwheel = AC Pan (Consumer 0x0238) |
| BH_MOUSE behavior | type 18 | tap=op (KEY/MOVE/SCROLL), hold=code | runtime-blob | BEHAVIOR passthrough | **gap** | engine fires cb, but keyboard_node **drops** the resolved POINTER descriptor (`main.c:1117-1142`) + no TS emit |
| mouse_op / button / dir | enums | KEY/MOVE/SCROLL/**DRAGSCROLL**; L/R/M/MB4/MB5; UP/DOWN/LEFT/RIGHT | runtime-blob | tap/hold or ACTION_BINDING | **gap** | unreachable until binding gap closes; DRAGSCROLL op added 2026-06-24 (backs `&dragscroll`) |
| pointer motion-rate hint | u16 | 0=default | runtime-blob | TBL_ACTION_BINDING arg1 | **gap** | hardcoded 0; no consumer reads it |
| DPI / CPI / sensitivity / acceleration / scroll-rate | — | **does not exist** | informational | — | **gap** | acceleration is by-design app-side; firmware emits raw deltas |
| `CONFIG_REMAPPR_HID_MOUSE` | Kconfig | bool | build-time | board Kconfig + DT | done | do not combine with keyboard HID on one image |

### 6.7 Input tuning + scan hardware (`boards/shields/.../*.overlay`, `lib/radio_proto/tdma.c`)
Almost entirely **build-time** today.

| Setting | Type | Range/Values | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|---|
| **debounce-down-ms / -up-ms** | DT (ms) | 2 / 5 on nrf52840_test | build-time | gpio-kbd-matrix DT | **gap** | App wants runtime — explicit `TODO(remappr-app)` in `nrf52840_test.overlay:50-54` |
| **poll-period-ms** | DT (ms) | 1 on nrf52840_test | build-time | gpio-kbd-matrix DT | **gap** | third member of runtime debounce triple |
| idle-mode / poll-timeout-ms | DT | "interrupt"\|"scan" | build-time | gpio-kbd-matrix DT | done | electrically correct as build-time |
| row/col-gpios, keymap, no-ghostkey | DT | board-specific | build-time | devicetree | done | §44.2 build-time → image |
| **in-polling-period-us (USB IN)** | DT (µs) | 1000 (=1kHz) on every board | build-time | zephyr,hid-device descriptor | **gap** | App wants 250/500/1000 selectable; in descriptor → needs re-enumeration; nRF52840 FS caps at 1kHz |
| out-polling-period-us | DT (µs) | 1000 | build-time | zephyr,hid-device | done | LED/control OUT, not latency-critical |
| TDMA kbd_every / kbd_phase | C const | radio_link 4/2 (=1000Hz @250µs) | (radio) | compiled in `radio_link.c` | **gap** | radio leg of report rate; not runtime |
| TDMA tick_us / ticks | C const | 250 (2Mbps) / 32 | informational | PHY-owned | done | |
| **release_debounce_ms** (runtime, §28) | u16 (LAYER) | safe-blob 5ms | runtime-blob | TBL_LAYER [6..7] | done | software defer-release, **NOT** matrix debounce |
| **press_debounce_ms** (runtime, §28) | u16 | normally 0 | runtime-blob | engine struct; **not in LAYER header** | **partial** | needs extended LAYER header |
| default_tapping_term_ms | u16 (LAYER) | safe-blob 200ms | runtime-blob | TBL_LAYER [4..5] | done | |

### 6.8 Profiles (`lib/profile_slots/`, control verbs 0x20-0x22) — app-ready
| Setting | Type | Range | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|---|
| profile_slot_count | Kconfig u8 | 1..8, default 5 | build-time | `CONFIG_REMAPPR_PROFILE_SLOT_COUNT`; discover via GET_PROFILE_STATUS data[0] | done | |
| active_profile_slot | u8 | 0..count-1; 0xFF=none | control | SELECT_PROFILE (0x21) arg[0] | done | |
| clear_profile | op | slot index | control | CLEAR_PROFILE (0x22) arg[0] | done | deletes bond, reopens pairing |
| profile_status_report | reply | 2 + count bytes | control | GET_PROFILE_STATUS (0x20): count, active, flags[]; flag bit0=bonded, bit1=connected | done | |
| next/prev | op | — | informational | **not** a control verb — compute `(active+1)%count` app-side | partial | lib-only |
| CAP_PROFILES gate | bit | 1<<1 | control | GET_CAPABILITIES | done | check before 0x20-0x22 |

### 6.9 OTA / firmware update (`lib/ota/`, `subsys/remappr/ota/`) — mostly internal/GAP
| Setting | Type | Range | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|---|
| bootloader_command.command/flags/image/delay_ms | wire struct | ENTER_DFU/ABORT/CONFIRM; ATOMIC_PAIR/FORCE; img 0/1; delay u16 | runtime-blob (node-bus) | node-bus pkt 0x0C (5B LE body) | **partial** | internal flood only; **no host control verb originates it** |
| ota_status state/error/percent/ux | FSM | IDLE..CONFIRMING/ERROR; 0..100 | informational | not on any wire | **partial** | not surfaced to app |
| mcumgr SMP firmware-update transport | binding | image upload/confirm | control | not bound to vendor-HID/SPI | **gap** | architecture plan §22; the app firmware-update flow is greenfield |
| real OTA board ops / signing keys / anti-rollback | — | — | build-time | — | **gap** | HW-gated; unbuilt |

### 6.10 Device info & capabilities the app reads back (`control.c` handlers)
| Setting | Type | Scope | Wire encoding | Status | Notes |
|---|---|---|---|---|---|
| GET_DEVICE_INFO reply | 16B | control | `[0..1]proto_min, [2..3]proto_max, [4..5]schema_version, [6]fw_major, [7]fw_minor, [8]fw_patch, [9..10]hw_rev, [11]has_active_config, [12..15]config_version` | done | no device-type / key count |
| GET_CAPABILITIES | u32 bitmask | control | CONFIG/PROFILES/RGB/LAYERS/DIAGNOSTICS/AUTH | done | reflects wired handlers |
| GET_DIAGNOSTICS | 49B frame | control | role, personality, flags, boot_attempts, reset_cause, config_version, module_count, enabled_modules, stack_min_free, 7 pools (used/cap) | done (gated) | only place role/personality/pool-headroom readback lives |
| pool capacities (max combos/macros/cells…) | u16 each | control | GET_DIAGNOSTICS pools[].capacity (when BUDGET_VALID) | **partial** | no dedicated limits verb |
| §4 hardware capability registry | u32, 17 bits | informational | **NOT exported over any verb** | **gap** | link-time DT-resolved; cap-bit values declared an ABI "matched by the host app" → read verb intended but unbuilt |
| device type / board id string / VID-PID echo | — | informational | — | **gap** | app can only infer class from diagnostics personality |
| key / position count, num_layers | — | informational | only via diagnostics CELLS pool capacity or the blob the app authored | **gap** in device-info | physical matrix is build-time |
| max payload / chunk size | — | informational | not advertised | **gap** | app must know 64B frame out-of-band |

### 6.11 Radio / host-link (informational — almost none is app-config)
| Setting | Scope | Status | Notes |
|---|---|---|---|
| host_link_priority | informational | done | **USB > BLE > 2.4GHz-radio+dongle**, chosen at runtime by availability |
| pairing model (TOFU, button-gated) | informational | done | physical SW1 press at dongle; app cannot trigger pairing over the wire |
| max_bonded_devices | informational | done | 7 (pipes 1..7) |
| TDMA grid / channel hop / keepalive / MIC sizes / proto version | informational | done | frozen wire constants; not app-config |
| USB VID/PID | build-time | done | dev defaults VID 0x1209, node PID 0x0001, dongle 0x0002; hosts discover without them |
| **report-rate ceiling** | runtime-blob (planned) | **gap** | the one app-facing radio constraint: clamp desired rate to **min(USB-cap, radio-cap)** — nRF52840 USB-FS = 1000 Hz hard cap; HS-USB MCU up to 8000 Hz; 2 Mbps ESB ~1-2 kHz |

---

## 7. Runtime-vs-build-time split (§44.2) made explicit

**Runtime → RMBC blob (the app produces, pushes via §18, firmware decodes):**
layers (cell grid), all behavior types, combos, tap_dances, macros (incl §17 private flag), mod_morphs, hold-tap timing/flavor/flags, conditional layers, key_overrides, leaders, subs, per-key RGB (TBL_RGB), personality (TBL_PERSONALITY), action bindings (TBL_ACTION_BINDING), and the **only** input-tuning fields currently on the wire: `default_tapping_term_ms` + `release_debounce_ms` (TBL_LAYER), plus (since the v2/v3 tail) press debounce, matrix press/release debounce and matrix poll period. `schema_version`/`config_version` live in the blob header.

**Build-time → firmware image (devicetree overlay / Kconfig — never pushable):**
keyboard matrix / pins / controller / kscan (incl. idle-mode; matrix debounce/poll defaults, which the blob can override), transform, WS2812 strip (chain-length/color-mapping/SPI/data-pin), split, USB **in/out-polling-period** (descriptor), TDMA grid (tick/ticks/kbd_every/kbd_phase), USB VID/PID, profile slot count, RGB Kconfig (`_MAX`/`_FRAME_MS`), OTA signing keys.

**Control protocol (verbs / auth-transport, not the blob):**
config push/commit/rollback/read, device info / schema / capabilities / diagnostics, profile status/select/clear, SET_RGB, SET_BASE_LAYER / GET_LAYER_STATE, the §19 X25519/AES-CCM sealed envelope.

**Editor metadata only (never reaches firmware):** `keyboard.keys[]` geometry/layouts — only `keys.length` (= num_positions) is used to size the blob.

---

## 8. DONE vs GAP summary

### What the firmware already accepts today (app can target now)
- **Full keymap/behavior catalog** — all **37 behavior types (0..36)** + combos, conditional layers, key_overrides, leaders, subs, tap-dances, mod-morphs, macros (v1+v2 private, HW-proven). Types 22..36 added 2026-06-24 (chord `key_mods`, `alt_repeat`, layer family `layer_mod`/`layer_tap_toggle`/`layer_lock`/`to_saved`, `gui_lock`/`secure`/`tune_term`, `unicode`/`autocorrect`, `auto_layer`, dynamic macros `macro_record`/`macro_play`, generic `peripheral`). The §44.3 plan table is **stale**.
- **The RMBC container codec** (header/CRC32/framing) + decoders for all consumed tables; dual-slot store with atomic monotonic commit; §21 re-validation. Unit-tested + fuzzed on `native_sim`.
- **Control protocol + §19 auth** — all verbs + sealed envelope; USB vendor-HID **HW-proven end-to-end** on STM32U5A5; BLE GATT code-complete (HIL pending).
- **Profiles** — enumerate/select/clear/status over the control transport.
- **RGB** — engine (6 effects + per-key map), node-bus service, TBL_RGB decoder, SET_RGB handler, build-time strip config.
- **Mouse data path** — accumulator + USB HID + radio payload (built-in personality).
- **Device info / capabilities / diagnostics** reads (4 verbs).

### What the app must build (greenfield)
1. **The production `remappr` TS compiler target** — this is the load-bearing missing link. Note: `compilers/remappr/index.ts` `lowerAction()` **already emits more than its header comment claims** (bare key_press, transparent, none, all four layer modes, sticky_key(mod), key_toggle, key_repeat, caps_word, system, mouse, output, lighting incl. HSV, macros, combos, conditionalLayers). It still does **not** emit: tap_hold/mod_tap/layer_tap, tapDances (SUBS), modMorphs, custom holdTaps, key_overrides, leaders, auto_shift, TBL_RGB. `blobWriter.ts` has unused `subsTable()`/`Flavor` scaffolding to wire up. **Also newly emittable (firmware ready 2026-06-24, mostly trivial `type`+`tap`/`hold`):** `key_mods`(22), `alt_repeat`(23), `layer_mod`(24), `layer_tap_toggle`(25), `layer_lock`(26), `to_saved`(27), `gui_lock`(28), `secure`(29), `tune_term`(30), `unicode`(31), `autocorrect`(32), `auto_layer`(33), `macro_record`(34), `macro_play`(35), `peripheral`(36); `&type "string"` → expand to a MACRO via the same ASCII→steps mapping as firmware `remappr_string_to_steps()`; sugar verbs (`&backlight/&haptic/&dragscroll/…`) lower to the canonical `type` + arg per §6.2.
2. **The host control client** (TS) — protocol framing, chunk loop, X25519/HKDF/AES-CCM auth handshake, RMBC seal-and-push. The Python `tools/control_cli/control_auth_cli.py` is the working reference (USB hidraw only; the BLE GATT host path is unwritten).
3. **The §17 private-macro flag set** app-side (firmware redaction is done + proven).

### §44.3 / §44.4 compiler gaps (close before relying on the row)
- ~~**modded key_press** ("Ctrl+C")~~ — **CLOSED 2026-06-24**: emit `key_mods` (type 22, tap=usage hold=mods). No more macro/key_override lowering needed.
- ~~**ext_power**~~ — **CLOSED**: emit `system` (type 16) with tap=`3` (EXT_POWER_TOGGLE); `cleareeprom`/`debug`/`nkro`/`swapkeys` likewise are system actions 4..7. `soft_off` = system tap=2.
- ~~**alt_repeat**~~ — **CLOSED**: emit type 23 (engine has the directional reverse-pairs table).
- **Consumer/System/Media HID pages (§44.4)** — `keyUsage()` hard-rejects page ≠ 7; the blob carries no page tag. Needs a page-tag/reserved-usage convention **and** a firmware consumer/system HID interface. The TBL_ACTION_BINDING path models consumer usages but is a separate additive path. (Unicode is now expressible via `unicode` type 31, but emission is per-OS host-side.)
- **trigger_positions / holdTriggerOnRelease** — STILL a wire gap: the DT front-end supports positional-hold (keymap-dsl P4a), but the **blob** decoder still hard-NULLs `trigger_positions` (no room in the 16B record → needs a sub-table/version bump); holdTriggerOnRelease has no wire field *and* no engine flag bit.
- **mod_morph keepMods** — only an all-or-nothing boolean; no per-mod suppress_mask (§44.2 footnote¹).
- **Encoder/slider INPUT tables** — a key can now *fire* `peripheral` verbs (type 36, incl. ENCODER kind) but the input-side **TBL_ENCODER/TBL_SLIDER** binding (rotate/slide → behavior) is still absent (both sides gap). The §5.2 `peripheral` dispatch is the key-action leg only.
- **Driver/dictionary backends** behind the new dispatch types: `peripheral` (haptic/audio/midi/… drivers), `autocorrect` (trie dictionary), `unicode` (per-OS sequence), full dynamic-macro fidelity (mods/timing). The behavior + sink path exists; these backends are app-side / HW-gated.
- **Advanced macro steps** (param/tap_time/pause_for_release), parametrized macros, studio_unlock, grave_escape (lower to mod_morph) — diagnostics/NONE today.

### The two new app-config asks (firmware GAP on both legs)
- **Runtime matrix debounce (down_ms/up_ms/poll_ms):** no blob field, no control verb. Design intent is documented in `boards/shields/nrf52840_test/nrf52840_test.overlay:50-54` (`TODO(remappr-app)`). Needs: a new runtime debounce table/header in RMBC, firmware applying it to gpio-kbd-matrix at runtime (Zephyr driver currently takes these from DT at init — needs driver support or a custom kscan), and §18 plumbing.
- **Runtime-selectable 250/500/1000 Hz report rate clamped to min(USB, radio):** no selector field, no clamp logic anywhere. USB period lives in the descriptor (re-enumeration needed); radio rate is the compiled `kbd_every`. Both legs must become runtime and a clamp added. Ceilings to encode: nRF52840 USB-FS = 1000 Hz hard; HS-USB MCU (STM32U5A5) up to 8000 Hz (a mouse concern); 2 Mbps ESB ~1-2 kHz.

---

## 9. First-session task list + open questions

### Concrete starting steps
1. **Read the contract from both sides at once:** `lib/config_blob/include/remappr/config_blob.h` (header + table ids + error codes) next to `remapprClientFirmware/src/config/compilers/remappr/blobWriter.ts`. Confirm the TS `TableId`/`BehaviorType` enums still match the firmware enums; note that blobWriter does **not** define ids 14-17 (KeyOverride/Leader/Personality/ActionBinding).
2. **Generate a golden cross-check loop:** emit a tiny blob from the TS compiler, run it through the firmware decoder fixtures in `tests/config_blob`, and diff against a known-good fixture. This is the safety net for every subsequent table.
3. **Fix the 16-byte BEHAVIOR record in any TS path that touches it** — ensure `sub_count` at [3] and `sub_index` at [14..15] are written.
4. **Port the host control client from the Python reference** (`tools/control_cli/control_auth_cli.py`): framing, 64B chunking, X25519/HKDF(`info="remappr-ctrl-auth session v1"`)/AES-128-CCM, the USB `SEAL_PLAIN=43` pad, the strict-increasing counter starting at 0, and 16B blob alignment.
5. **Wire the missing composite emitters** in `compilers/remappr/index.ts`: tap_hold/mod_tap/layer_tap, tapDances (build SUBS), modMorphs, custom holdTaps, key_overrides, leaders — all of which the firmware already decodes.
6. **Add the TBL_RGB encoder** (firmware decode is done): mode/flags/num_layers/num_positions + RGB888 cells; remember `num_positions = keys.length`.
7. **Expand global defaults per-record at encode time:** stamp `quickTapMs` onto each tap-hold record and `comboTimeoutMs` onto each combo (no global wire field exists for either).
8. **Render device state from reads:** GET_DEVICE_INFO + GET_CAPABILITIES + (gated) GET_DIAGNOSTICS for the config-version optimistic-concurrency check and the pool-headroom UI.

### Open questions to resolve early
- **Consumer/media keys (§44.4):** will the cell-level usage gain a page tag, or will the app route media keys through TBL_ACTION_BINDING (kind=CONSUMER)? This blocks any volume/media keycap. The firmware keyboard HID interface is keyboard+mods only today.
- **Runtime debounce + report-rate:** these need a *new* RMBC table/field and firmware runtime support before the app can ship the UI. Decide the wire shape (the overlay TODO proposes a per-board `{down_ms,up_ms,poll_ms}` debounce field) and whether report-rate is a separate field with a firmware-side `min(USB,radio)` clamp.
- **`config_version` bump policy:** `emitBlob` currently hardcodes `1` (`index.ts:454`). The app must own monotonic increment-per-push (and persist it) or COMMIT will reject re-pushes with ERR_VERSION.
- **BLE host path:** the Python reference drives USB hidraw only; the BLE GATT client (svc `52454d50-…0001`, encrypted chars) is entirely unwritten and HIL-unproven on firmware too.
- **OTA UX:** the app firmware-update flow has no documented control verb — it must go through mcumgr SMP, which is not yet bound to the vendor-HID transport. Treat OTA as a separate, later milestone.

---

## 10. Addendum — verified corrections (completeness pass)

A multi-agent verification pass re-checked every firmware claim in this doc against the source (16-byte BEHAVIOR record offsets, auth nonce/AAD/HKDF info string, the 16-byte device-info reply, combo framing, capability bits, status codes — all confirmed; **no invented settings**). Six load-bearing additions to fold into your reading:

1. **LIGHTING sat/val are truncated to `u8` at the wire (see §6.2/§6.5).** `lib/behavior/behavior.c:1126-1127` casts `(uint8_t)quick_tap_ms`→sat and `(uint8_t)require_prior_idle_ms`→val; only **hue** keeps the full `u16` (`tapping_term_ms`, so 0..360 is safe). Canonical sat/val 0..100 fit fine, but the compiler **must clamp sat/val to 0..255** — anything higher wraps silently.

2. **Effective per-chunk blob payload (fold into §4.2 `WRITE_CONFIG_CHUNK` and §9 task #4).** USB **unsealed** = 64 − 4 (req hdr) = **60 blob bytes/chunk**. USB **sealed** = 64 − 1 (`0xE1` tag) − 4 (ctr) − 16 (AEAD tag) − 4 (inner req hdr) = **39 blob bytes/chunk** (inner plaintext padded to `SEAL_PLAIN=43`). Size the chunk loop to **39/60**, not 64.

3. **`READ_CONFIG_CHUNK` (0x15) redacts private macros (§17).** Private-macro step bytes read back **zeroed by design**. A write → read-back → diff verification will mismatch on those steps — that is **not** a write failure.

4. **Blob-decode result codes — distinct from the §4.1 control status codes** (`lib/config_blob/include/remappr/config_blob.h:81-94`): `OK=0, TRUNCATED=-1, MAGIC=-2, READER_VER=-3, CRC=-4, TABLE_FRAME=-5, MISSING=-6, TABLE_VER=-7, BOUNDS=-8, REFERENCE=-9, CAPABILITY=-10 (reserved), BUDGET=-11 (reserved)`. `VALIDATE_CONFIG`/`COMMIT` rejections map from THESE — render both tables so the user learns *why* a blob was refused.

5. **The 16 `BH_LIGHTING` actions** (`lib/behavior/include/remappr/behavior_table.h:128-145`): `0 TOGGLE, 1 ON, 2 OFF, 3 BRI_UP, 4 BRI_DOWN, 5 HUE_UP, 6 HUE_DOWN, 7 SAT_UP, 8 SAT_DOWN, 9 EFFECT_NEXT, 10 EFFECT_PREV, 11 SPEED_UP, 12 SPEED_DOWN, 13 CYCLE, 14 COLOR, 15 SET`. The header guarantees this order maps **1:1 to the canonical TS `LightingAction` enum** — load-bearing for the compiler author.

6. **BLE: negotiate ATT MTU ≥ 67 BEFORE the first chunk (§4.4).** 64-byte fixed frame + 3-byte ATT header. Without it **every** `WRITE_CONFIG_CHUNK` fails — a hard precondition, not a nicety.

