## 43. Feature Enhancement Roadmap (M13+)

*Added 2026-06-16. Goal: bring remappr's keyboard feature set to parity with — and past —
external-firmware and external-firmware, while keeping the firmware's defining advantage: **everything is runtime-
configurable through the binary config blob** (§19/§21), not compile-time devicetree.*

### 43.1 Provenance / license (read first)

external-firmware is GPL-2.0. **No external-firmware code may be copied or transliterated** into this tree. external-firmware is used
only as a *feature catalogue* — what knobs exist, what semantics users expect. external-firmware is
permissively licensed (MIT) and Zephyr-based, so it is a valid *architectural* reference,
but remappr does not adopt its devicetree-as-config model. All implementations here are
clean-room: spec the behavior, then write it against remappr's own engine/blob.

### 43.2 Where remappr already wins

remappr's config model is **VIA/external-firmware-shaped, not external-firmware-shaped**: the app compiles JSON → a
binary blob; the firmware validates (§21 final gate), stages, and atomically activates it
(§19 dual-slot). That is strictly more capable than external-firmware's compile-time devicetree, and the
control transport is already transport-agnostic (USB vendor HID, BLE GATT, dongle bridge) —
external-firmware Studio's painful BLE path is a non-issue here.

What's missing is **breadth of behaviors** and a **granular live-edit layer**. This roadmap
adds both without changing the core model.

### 43.3 The composability foundation (M13.0 — prerequisite for half of the rest)

The v1 engine (`lib/behavior`) dispatches each keymap cell inline in `on_press()`. Macros,
tap-dance, and mod-morph all need **one behavior to invoke another** — a re-entrant
invocation primitive. This is the genuinely-better answer to "flat dispatch table vs. ?":
a registered dispatch table *plus* a behavior-invocation path.

Two additive pieces:

1. **`apply_behavior(e, pos, bh, now)`** — extract the `on_press()` switch body into a
   callable so composite behaviors can run a chosen sub-behavior through the full pipeline
   (output ownership, layer push, sticky, etc.). Pure refactor; existing suites stay green.

2. **Sub-behavior pool on the keymap** — `remappr_keymap.subs[] / num_subs`, mirroring how
   combos already reference a `positions[]` pool. A composite cell carries
   `sub_index`/`sub_count` into `subs[]`. This single representation serves **mod-morph
   (2 subs), tap-dance (N subs), macro (N subs + timing)**. Decoders re-validate every
   sub-index against the pool (§21).

3. **Self-describing behavior metadata** — each behavior type exposes id, name, param shape.
   This is what lets the live-edit layer (§43.7) beat VIA: the app needs **zero per-keyboard
   JSON** because the firmware describes its own capabilities over the wire.

Blob: add `REMAPPR_TBL_SUBS` (sub-behavior list) alongside the existing reserved table ids.
Unknown-table skipping (§19) makes this backward-compatible.

### 43.4 Track A — finish the half-built (highest ROI; slots already reserved)

| Feature | Blob slot | Work |
|---------|-----------|------|
| **Mod-morph** | TBL_BEHAVIOR + SUBS | *first slice, M13.0 reference* — pick sub by held mods, optional mod-suppression. Powers grave-escape, space-cadet. |
| **Tap-dance** | TBL_TAPDANCE (new) + SUBS | count taps within term → invoke sub[count-1]; reuses tap-hold timer + capture/replay. |
| **Macros** | TBL_MACRO (reserved) | step list (tap/press/release/wait/param) played via injected-time tick; behavior queue depth = Kconfig. |
| **Mouse config** | TBL_MOUSE (reserved) | runtime CPI, accel curve params, drag-scroll, auto-mouse-layer. |
| **Encoders** | TBL_ENCODER (new) + node-proto INPUT_ENCODER (reserved) | per-layer CW/CCW → behavior; wire the existing CAP_ENCODER. |
| **Aliases** | TBL_ALIAS (reserved) | named keycode aliases resolved at decode. |

### 43.5 Track B — new behaviors (clean-room from external-firmware/external-firmware catalogue)

- **caps-word** — auto-shift word, self-cancel on word-break key.
- **key-overrides** — (mods+key) → (mods+key), with negative-mod masks + per-layer gating.
- **auto-shift** — long-press of a normal key emits its shifted form.
- **autocorrect** — trie dictionary in blob; firmware does trie lookup only (no JSON).
- **repeat / alt-repeat** — re-emit last key (+ its mods); alt table for opposites.
- **leader key** — sequence (≤5) → behavior; per-key timeout.
- **toggle-layer (TG)** + **key-toggle (KT)** — trivial new dispatch cases (no SUBS).
- **conditional / tri-layer** — `if-layers → then-layer`, evaluated on layer-state change.
- **one-shot tap-to-lock** — extend sticky mod/layer with a tap-count lock.
- **output-select / BT-profile / soft-off** — expose existing profile + power paths as keys.

### 43.6 Track C — RGB + mouse depth

- **RGB**: extensible effect ids (drop the frozen 6), reactive/keypress effects, per-layer
  indication, indicator LEDs (caps/layer/profile). Effect registry mirrors the behavior
  registry so the app discovers available effects at runtime.
- **Mouse**: acceleration curve modes (accel / constant / kinetic-style — clean-room, no external-firmware
  math copied), drag-scroll, auto-mouse-layer, and a external-firmware-style **input-processor chain**
  (scale → transform → temp-layer) for physical pointing devices.

### 43.7 Track D — live-edit, better than external-firmware Studio / VIA

Built on §43.3's self-describing metadata. New control verbs (append to `enum
remappr_control_cmd`, §18) layered on top of the existing stage/commit machinery.

#### 43.7.1 Standardized request/response envelope (mandatory)

Live-edit must NOT be a pile of ad-hoc per-verb frames. Every live-edit op shares **one
versioned, self-describing envelope** so a single app grammar covers today's ops and every
future addition. It rides inside the existing §18 control frame (`u8 cmd | u8 seq | u16
arg_len | arg[]` ⇄ `u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]`); the
envelope is the `arg[]` / `data[]` body:

```text
request  body : u8 proto_ver | u8 op | u16 flags | TLV params...
response body : u8 proto_ver | u8 op | u16 result_flags | TLV results...
TLV item      : u16 tag | u16 len | u8 value[len]
```

Forward-compat rules, identical in spirit to the blob (§19):

- **TLV, not fixed structs** — params/results are tag-length-value. Readers **skip unknown
  tags**; new fields are added as new tags (append-only). Old firmware tolerates a newer app
  sending extra tags; a newer app tolerates an older firmware omitting them.
- **`op`** is a single enum across all edit operations (PATCH_BINDING, PATCH_COMBO,
  PATCH_SUB, GET_KEYMAP_META, …) — adding an op never changes the framing. Unknown op →
  stable status `ERR_OP` (reply still well-formed: echoes proto_ver + op).
- **`proto_ver`** gates breaking changes only (a tag's meaning/layout changing). Bumped
  rarely; both sides negotiate the min common version.
- **Stable status** — the outer `status` byte stays the append-only `enum
  remappr_control_status`; envelope-level detail rides a `TAG_ERROR` result TLV.
- **Self-describing** — `GET_BEHAVIOR_CATALOG` / `GET_KEYMAP_META` advertise `proto_ver`,
  the supported `op` set, and each op's accepted tags, so the app **discovers** capability
  instead of hard-coding per-firmware/per-keyboard knowledge (VIA's per-board-JSON pain
  eliminated). Every node serves the same envelope regardless of transport.
- **`seq` echo + idempotency** — response echoes the request `seq` (already in §18); patch
  ops carry a `TAG_CONFIG_VERSION` so a stale/replayed edit is rejected, not misapplied.

This one contract is what lets §43.8's later milestones add ops/fields without a wire break.

#### 43.7.2 Three message classes + the typed attribute model

Request/response alone is the wrong shape for half of what the app needs: a key press, an
encoder turn, a caps-lock LED change are **asynchronous pushes**, not replies — and a verb
per thing (SET_RGB, GET_LAYER_STATE, …) does not scale to sliders, encoders, battery, lock
LEDs. The standard is **three message classes over the one envelope (§43.7.1)** plus a
self-describing **typed attribute** namespace:

1. **Command** (app → node, req/resp, `seq`-correlated): `GET_ATTR`, `SET_ATTR`,
   `SUBSCRIBE_ATTR`, `UNSUBSCRIBE_ATTR`, `GET_CATALOG`.
2. **Notify** (node → app, async, no request): `NOTIFY_ATTR`, emitted **only while the app
   holds a subscription** for that attribute. This *is* the "gated by a flag" requirement —
   live input/encoder/slider/LED streams flow only when subscribed; unsubscribe (or
   disconnect) stops them, so the feature is off when not active. Replaces the bespoke M12.2
   `control_emit_input` gating with a uniform mechanism.
3. **Catalog** (self-describing): the node enumerates its attributes and descriptors, so the
   app carries **zero hardcoded per-keyboard knowledge**.

Everything the app observes or controls is a **typed attribute** addressed by a stable
`u16 attr_id` in a domain namespace:

```text
descriptor : u16 attr_id | u8 type | u8 access | u16 unit/range | name(TLV)
  type    = bool | u8 | u16 | i32 | enum | event | blob
  access  = bits: R(read) W(write) N(notify) ; absence of a bit = unsupported
```

| Attribute (example)              | type  | access | source                       |
|----------------------------------|-------|--------|------------------------------|
| `input.key_event`                | event | N      | matrix (stateless stream)    |
| `input.encoder[n].position`      | i32   | R N    | rotary encoder               |
| `input.slider[n].value`          | u16   | R N    | analog control               |
| `led.caps_lock` / `led.num_lock` | bool  | R N    | HID OUT report from host     |
| `rgb.effect` / `rgb.hsv` / `rgb.speed` | enum/u8 | R W N | RGB engine               |
| `layer.active` / `layer.base`    | u8    | R W N  | behavior engine              |
| `battery.level`                  | u8    | R N    | fuel gauge                   |

Two distinctions these cases force:

- **State attr vs event attr.** A state attr has a current value (gettable + notify-on-change:
  encoder position, lock LED, live RGB). An event attr is transient (notify-only, no stored
  value: a key press). The `type=event` + access=`N`-only encodes it.
- **Capability gating = presence, not a side flag.** A keyboard with no encoder simply does
  not list `input.encoder*` in its catalog (or lists access=none). The app decides "this
  feature works" by catalog membership — there is no separate enable flag to keep in sync.

This collapses today's special-case verbs — `SET_RGB`, `GET_LAYER_STATE`, the M12.2 live
input stream, profile status, battery — into `GET/SET/SUBSCRIBE/NOTIFY` over the attribute
namespace. A future capability = a new `attr_id`; an older app ignores unknown ids exactly
like unknown TLV tags (§43.7.1). This is the mature-protocol pattern (Matter cluster
attributes, HomeKit characteristics, GATT notify, MIDI-2 property exchange).

**Boundary with config editing.** Runtime *attributes* are volatile (live RGB value, encoder
position, key events) and apply immediately. *Config editing* (§43.7.3) is persistent
structure (bindings/combos/subs) staged against the dual-slot store and committed atomically
(§19). Both ride the §43.7.1 envelope, but config patch is transactional; attributes are
live. Where they overlap — e.g. RGB — the persisted *effect config* lives in the blob and the
live *effect state* is an attribute mirror of it.

#### 43.7.3 Entities, actuators, bulk payloads, real-time loops

Richer hardware — displays, motorized faders, motorized/haptic encoders (BLDC motor + a
magnetic position encoder, i.e. a "smart knob"), joysticks — does not fit a flat scalar list.
Three formalizations make the attribute model (§43.7.2) cover them:

**(a) Entity grouping (catalog gains a tier).** A physical thing is one *entity* that owns
several attributes — Matter's endpoint → cluster → attribute hierarchy.

```text
catalog : entity[] ; entity = { u16 entity_id | u16 entity_type | attr_id[] }
```

A smart encoder is one entity exposing `position`, `button`, `target`, `haptic_profile` (and
maybe an LED-ring). A joystick is one entity with `x`/`y`/`z`/`buttons`. The app renders
"Encoder 1" as a unit instead of guessing which loose attributes belong together.

**(b) Actuators split setpoint (W) from measured (R+N).** For anything the app *commands* and
that also *moves on its own*, target ≠ instantaneous value, so use two attributes:

| Entity                | attribute            | type | access | meaning                       |
|-----------------------|----------------------|------|--------|-------------------------------|
| `motor_fader[n]`      | `target`             | u16  | W      | app-commanded position        |
|                       | `position`           | u16  | R N    | measured; notifies on user grab |
|                       | `motor.profile`      | blob | R W    | travel/force/endstop config   |
| `smart_encoder[n]`    | `position`           | i32  | R N    | continuous magnetic position  |
|                       | `button`             | bool | R N    | press state                   |
|                       | `target`             | i32  | W      | detent target / snap          |
|                       | `haptic_profile`     | blob | R W    | detent count/strength, endstops |
| `button[n]`           | `state`              | bool | R N    | (trivial)                     |
| `joystick[n]`         | `x`/`y`/`z`          | i16  | R N    | axes                          |
|                       | `buttons`            | u16  | R N    | bitmap                        |

**(c) Three value shapes (the `type` field, §43.7.2).** Not everything is a scalar:

- **scalar** (bool/u8/u16/i32/enum) — rides a TLV directly.
- **structured/blob** (display framebuffer, motor/haptic profile) — **chunked** GET/SET that
  reuses the config write-chunk mechanism (§18); the descriptor advertises max size + format.
- **stream/event** (key press, raw joystick samples) — notify-only, no stored value.

**Displays** are a blob-valued entity whose descriptor advertises
`resolution | color_depth | render_mode`, with two modes both supported: *firmware-widget*
(the existing OLED service §M10c floods DISPLAY_DATA — layer name, battery) and
*app-raw-framebuffer* (the app pushes bitmaps via chunked SET). The app reads the catalog to
learn which the panel offers.

**(d) Real-time loops stay in firmware (hard boundary).** A motorized-fader servo or a
smart-knob haptic loop runs at ~kHz with force feedback; it **must not** run over the wire.
The closed loop lives on-device (alongside the behavior engine, on the fast path). The app
only *configures the profile* (detents, endstops, target) and *observes a downsampled*
`position` over the slow control path. Per-sample motor traffic never touches the protocol —
this is the same fast-path / slow-path split (§18) that keeps HID separate from control.

**(e) HID-class inputs report to the host directly AND mirror as attributes.** A joystick,
gamepad, or programmable button sends its HID report to the host on the fast path; the
attribute mirror exists only for the app to observe/configure — exactly the dual nature
keyboard keys already have (HID out to host + an attribute mirror for the editor).

#### 43.7.4 Config-editing operations

- **Granular patch verbs** — `PATCH_BINDING(layer,pos,behavior)`, `PATCH_COMBO`,
  `PATCH_SUB` — edit one cell without re-pushing the whole blob. Applied to the RAM scratch
  keymap, hot-swapped via `remappr_engine_set_keymap()` (already atomic, §19), with the
  delta journaled so a later `COMMIT_CONFIG` persists it.
- **Live-apply + instant revert** — edits take effect on the next keypress with no reflash,
  no reboot; `ROLLBACK_CONFIG` reverts to the active slot.
- **Capability/metadata introspection** — `GET_BEHAVIOR_CATALOG`, `GET_KEYMAP_META`
  (layers, positions, layout) so the editor is **generic across keyboards** — VIA's biggest
  pain (per-board JSON) eliminated.
- **Transport parity** — same verbs over USB + BLE + 2.4 GHz dongle bridge (Studio's BLE
  path is slow/fragile; remappr's is uniform).

Security: gate write/patch verbs behind the existing unlock/secure path; idle re-lock.

### 43.8 Suggested ordering

```
M13.0  composability foundation (apply_behavior + subs pool)             ✅ DONE
M13.1  mod-morph (engine + blob decode + tests)                          ✅ DONE
M13.2  tap-dance ✅ DONE ; macros ✅ DONE (engine + blob + tests)
M13.3  toggle-layer, key-toggle, caps-word, conditional layers           ✅ DONE
M13.4  repeat ✅ DONE ; auto-shift ✅ DONE ; key-overrides ✅ DONE ;
       leader ✅ DONE (engine + blob + tests) ; autocorrect  ← next
M14.0  live-edit envelope + attribute model (GET/SET/SUBSCRIBE/NOTIFY) + catalog;
       config patch verbs on top (Track D, §43.7)
M14.1  RGB effect registry + reactive/indicator effects
M14.2  mouse accel/drag-scroll/auto-layer + input-processor chain
M14.3  encoders + aliases + mouse/profile/power-as-keys
```

Every feature is: **blob table (or sub) → decoder w/ §21 re-validation → engine executor →
native_sim ztest suite → app-side TS compiler support**. The firmware side is the gate; the
app owns JSON and migration (§21).
