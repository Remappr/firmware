## 44. Canonical JSON ↔ binary config blob (the board-config contract)

*Added 2026-06-17. The board is configured from the **remappr JSON** (the same format the
remappr-builder edits). This section is the authoritative contract that maps that JSON onto
the firmware's binary config blob (§19) so the app and firmware agree on one wire format.*

### 44.1 Repo topology + pipeline

```
remappr-builder (React/Vite, MIT)        ── visual editor; reads/writes JSON
  └─ depends on ──────────────────────────┐
remapprClientFirmware/src/config/         │ ── canonical schema + compilers (TS)
  types.ts        canonical types (CanonLayer/CanonAction/CanonTapHold/…)
  schema.ts       Zod surface schema (+ .describe() → editor tooltips)
  normalize.ts    surface → canonical (expand mod_tap→tap_hold, "Ctrl+C"→key+mods,
                  resolve keycodes + layer names)
  keycodes.ts     CanonicalKeyId catalog (name/alias → canonical id)
  compiler.ts     per-target compile; targets today: 'external-firmware' | 'external-firmware' | 'vendor-device'
  compilers/      one module per target  ← ADD a 'remappr' target here

Pipeline the board needs:
  JSON (surface) → normalize → canonical
       → NEW 'remappr' compiler target → RMBC blob bytes (§19, this firmware's wire format)
       → control transport WRITE_CONFIG_BEGIN/CHUNK/COMMIT (§18)
       → firmware validates (§21 final gate) → decodes (lib/config_blob) → activates (engine §28)
```

**The missing piece is the `remappr` compiler target** — a TS encoder that serializes canonical
config to the exact blob layout in `lib/config_blob/keymap_decode.c`. The firmware side already
decodes it; nothing in the firmware parses JSON (§21 unchanged).

### 44.2 Runtime blob vs build-time config (critical split)

The JSON `ConfigKeymap` carries **two different kinds** of data:

| JSON section | Kind | Where it goes |
|---|---|---|
| `layers`, `combos`, `tapDances`, `macros`, `modMorphs`, `holdTaps`, `conditionalLayers`, per-key RGB, `defaults`, `meta` | **runtime** | the RMBC blob, pushed/committed live (§19) — changes with no reflash |
| `keyboard.matrix`, `keyboard.pins`, `keyboard.controller`, `keyboard.hardware`, `kscan`, `transform`, `ws2812`, split | **build-time** | the firmware image (devicetree / Kconfig / board def) — needs a rebuild |
| `keyboard.keys` geometry, layout variants | **metadata** | editor + catalog only; not needed by the engine (positions are indices) |

Only the runtime rows are encoded into the blob. Build-time rows drive how the firmware is
*built* for a board (today: the nrf52840_test shield, STM32U5A5, etc.) — they are not pushed at
runtime. The contract below covers the runtime rows.

### 44.3 Action → behavior mapping

`CanonAction` (normalized) → engine `remappr_behavior` (`include/remappr/behavior_table.h`) +
blob table (`enum remappr_table_id`). ✅ = implemented, ⛔ = gap (feeds §43 roadmap).

| Canonical action | Blob encoding | Engine type | Status |
|---|---|---|---|
| bare key / `key_press {key}` | BEHAVIOR `tap`=usage | `BH_KEY` | ✅ |
| `key_press {key, mods}` (e.g. "Ctrl+C") | BEHAVIOR `tap`=usage + `hold`=mod mask | `BH_KEY_MODS` | ✅ |
| `tap_hold` / `mod_tap` | BEHAVIOR tap+hold(mods)+flavor+timing | `BH_MOD_TAP` | ✅ |
| `tap_hold` / `layer_tap` | BEHAVIOR tap+hold(layer)+flavor+timing | `BH_LAYER_TAP` | ✅ |
| `layer {mode:momentary}` | BEHAVIOR hold=layer | `BH_MOMENTARY` | ✅ |
| `layer {mode:to}` | BEHAVIOR hold=layer | `BH_TO` | ✅ |
| `layer {mode:toggle}` | BEHAVIOR hold=layer | `BH_TOGGLE_LAYER` | ✅ |
| `layer {mode:sticky}` | BEHAVIOR hold=layer | `BH_STICKY_LAYER` | ✅ |
| `sticky_key {key}` | BEHAVIOR hold=mod mask | `BH_STICKY_MOD` | ✅ |
| `transparent` / `none` | BEHAVIOR | `BH_TRANS` / `BH_NONE` | ✅ |
| `tap_dance {ref}` | BEHAVIOR(sub_index/count) + SUBS + per-tap term | `BH_TAP_DANCE` | ✅ |
| `mod_morph {ref}` | BEHAVIOR hold=mods + SUBS[2] + suppress mask | `BH_MOD_MORPH` | ✅ (¹) |
| `caps_word` | BEHAVIOR + modal state | `BH_CAPS_WORD` | ✅ |
| `key_toggle {key}` | BEHAVIOR tap=usage | `BH_KEY_TOGGLE` | ✅ |
| `key_repeat` | BEHAVIOR | `BH_KEY_REPEAT` | ✅ |
| `grave_escape` | express as `mod_morph` | `BH_MOD_MORPH` | ✅ (compile-time lowering) |
| `macro {ref, param}` | TBL_MACRO (id 6) + NAMES (id 19) + BEHAVIOR ref | `BH_MACRO` | ✅ (³) |
| `output {action, profile}` | BEHAVIOR + profile verbs (§13) | `BH_OUTPUT` | ✅ |
| `lighting {target, action, hsv}` | BEHAVIOR + RGB path (§7) | `BH_LIGHTING` | ✅ |
| `mouse_key/move/scroll` | BEHAVIOR (op in `tap`, code in `hold`) | `BH_MOUSE` | ✅ (⁴) |
| `bootloader` / `reset` / `soft_off` | BEHAVIOR (`tap`=system action) | `BH_SYSTEM` | ✅ |
| `ext_power {action}` | BEHAVIOR (`tap`=ext-power action code) | `BH_SYSTEM` | ✅ |
| `studio_unlock` | live-edit unlock | — | ⛔ Track D (§43.7) |
| `combos[]` | TBL_COMBO (positions, timeout, layer, output) | combo engine | ✅ |
| `conditionalLayers[]` | TBL_CONDITIONAL id 13 (if-layers → then-layer) | conditional eval | ✅ |
| `holdTaps[]` custom (`holdTriggerKeyPositions`, `holdTriggerOnRelease`, `retroTap`, `requirePriorIdleMs`) | BEHAVIOR flags + TBL_POSHOLD id 18 | tap-hold engine | ✅ (²) |
| encoder bindings (detent CW/CCW + press) | TBL_ENCODER id 20 + input attrs (§43.7.3) | encoder engine | ✅ (⁴) |
| slider bindings | (no blob table) | ADC `ui_input` path | ⛔ no `TBL_SLIDER` |

(¹) mod-morph: JSON `keepMods` now rides an explicit `suppress_mask = mods & ~keepMods` on the wire
(carried in the sub-behavior's `tap` slot; `tap`=0 falls back to the legacy suppress-all-trigger-mods
boolean `REMAPPR_BHF_MORPH_SUPPRESS_MODS`). Implemented — no longer a refinement.

(²) tap-hold: `trigger_positions` (positional hold) + `holdTriggerOnRelease` now decode into the
BEHAVIOR record via `TBL_POSHOLD` (id 18) and are honored by the engine (alongside
timing/flavor/retro_tap/quick_tap/require_prior_idle). Residual: a positional-hold list *inside a
composite* (mod-morph / tap-dance sub-behavior) is still dropped.

(³) macro `param`: honored host-side by cloning the macro per call-site for a single 1→1 remap; a
multi-param macro (from→to ≠ 1→1) is rejected at compile time — a documented limit, not a wire gap.

(⁴) mouse/encoder: the keymap *bindings* (`BH_MOUSE`; `TBL_ENCODER` id 20 detent/press) are wired
end-to-end; the separate `TBL_MOUSE` (id 8) carries pointer *settings*. The physical pointer/rotary
*driver glue* (hardware motion → engine) is HIL-deferred, and the keyed `encoderBindings` authoring
form is not yet lowered.

### 44.4 Keycode model

JSON keycodes are **string tokens** ("A", "KC_SPC", "Volume Up", "key.keyboard_spacebar"),
resolved by `keycodes.ts` to a `CanonicalKeyId`. The `remappr` compiler target resolves each
`CanonicalKeyId` → a **HID usage** and writes the `u16` into the blob's `tap`/`hold` fields. The
firmware stays usage-based (it never sees names) — the compiler owns the name→usage table (§21).

**Gap — usage pages.** Keyboard usages (0x04–0xE7) fit one `u16`. But `Volume Up`, media, and
system-control keys are on the **Consumer / System** HID pages, which the firmware HID layer does
not expose yet (§43, keyboard+mods only). The blob field must carry the **page** too — either a
small page tag alongside the usage, or a reserved usage-space convention. Decide before encoding
consumer keys. (Firmware-side: add the consumer/system HID interface.)

### 44.5 Versioning + identity

- JSON: `schemaVersion: 1`, `kind: "remappr.keymap"`. Blob: `schema_version` + `config_version`
  (monotonic) in the header (§19). The `remappr` target maps JSON `schemaVersion` → blob
  `schema_version`, and bumps `config_version` per push so the firmware rejects stale configs.
- `meta.vendorId/productId` → USB IDs (build-time, `REMAPPR_USBD_PID`); `meta.name` → product
  string. `external-firmware.uid`/`unlockKeys` → security identity (Track D / §43.7 unlock).
- Forward-compat: unknown blob tables are skipped (§19); the `remappr` target may emit tables the
  running firmware predates, and older firmware ignores them — same rule as the live-edit TLV
  (§43.7.1).

### 44.6 Build order

1. **Firmware**: the §44.3 behavior/table gaps are closed — macros, toggle-layer, caps-word,
   key-toggle, conditional-layers, output/lighting/mouse/system, and encoder bindings all decode +
   dispatch today. Remaining: slider input (no `TBL_SLIDER`), the consumer HID + usage-page model
   (§44.4), and the HIL-gated driver glue (physical pointer / rotary → engine).
2. **TS `remappr` target** (`remapprClientFirmware/src/config/compilers/remappr/`): canonical →
   RMBC bytes. Golden-fixture-locked against the firmware decoder (feed the same fixtures both
   sides decode — the firmware's `tests/config_blob` blobs become the cross-check).
3. **Transport**: app pushes the blob over the existing control verbs (§18); firmware already
   validates/decodes/activates. No new firmware transport needed for the basic path.

A blob the TS target emits and the firmware's `remappr_config_decode_keymap` accepts (with a
matching golden fixture on both sides) is the definition of done for "JSON configures the board".

### 44.7 Validated against a real export

Checked against `~/Downloads/my_keyboard.keymap (1).json` (a 42-key Corne, `target:"external-firmware"`):

- Root keys exactly `{schemaVersion:1, kind:"remappr.keymap", meta, keyboard, layers}`; the
  optional arrays (combos/tapDances/macros/modMorphs/holdTaps/conditionalLayers) are simply
  absent — the encoder must treat them as optional.
- `keyboard.keys` is **geometry only** (`x,y,r,rx,ry`) with **no matrix and no explicit index**.
  The binding at `layers[L].bindings[i]` maps to **physical position `i`** (array order). So
  `num_positions = keyboard.keys.length` and the encoder MUST reject any layer whose
  `bindings.length != keys.length`. (This board: 42 keys, 42 bindings.)
- Build-time block present as predicted (§44.2): `controller{board:"nice_nano_v2",
  shield:"corne_left"}`, `hardware.ws2812{spi,dataPin,chainLength}`, `firmwareConfig{ble,softOff,
  extPower,pointing,usbLogging}`, `split:true`, `lighting.underglow`. None of these enter the blob;
  they configure the firmware build. **No `matrix`** — it comes from the shield definition.
- Every binding is a **bare keycode string**, including modifiers used as plain keys
  (`"LSft","LGui","LAlt","RAlt"` → modifier HID usages; the engine's `output_usage` already routes
  `REMAPPR_USAGE_IS_MOD`) and glyph/abbrev tokens (`"␣"` space, `"←"`, `"Ret"`, `";"`, `"'"`,
  `"/"`). These resolve through `keycodes.ts` to a `CanonicalKeyId` → HID usage in the TS encoder;
  the firmware only ever sees the `u16` usage (§44.4).

Net: the contract holds unchanged. The thinnest end-to-end slice (encode this file's single
all-bare-keys layer → BEHAVIOR+LAYER+BINDING tables → RMBC blob → firmware decode golden test)
is the right first proof that JSON configures the board.
