# Remappr Keymap & Physical-Layout DSL (devicetree)

Status: **IMPLEMENTED** (P1–P4 built, committed, pushed; HW-proven on STM32U5A5).
Contract for a devicetree front-end that unifies the matrix, the per-key behavior
(`actions`), and the physical layout (`placement`) into one `keymap` node, with sane
defaults omitted. Phased build (§10). **The full §5.2 action catalog is complete as of
2026-06-24** — every row is `have`/dispatch, zero `TODO`. See the status box after §10.

## 0. Naming policy (hard rule)

**No identifiers from other firmware appear anywhere** — not in bindings, macros, properties,
keycodes, comments, or docs. The vocabulary below is original. Prior-art firmwares
informed *which features exist*; none of their names are used. (Their docs are
inspiration only; we copy neither text nor code.)

Wire convention: little-endian, as today.

## 0.5 Source of truth & build generation

The **JSON board config is the single source of truth.** A user (or the remappr app)
authors one JSON document describing the board — MCU/role, hardware (matrix, buttons,
encoders, sliders, RGB, displays, …), physical layout, and the keymap (layers +
actions). The **build generates** everything Zephyr needs from it:

```
device JSON ──(board-gen)──▶ boards/shields/<slug>[_<node>]/   shield: pins, matrix, parts, ports,
   │                                                           controller facts (safe-boot, status LED,
   │                                                           fw-update route, watchdog, USB speed)
   ├────────────────────────▶ <slug>.build.json                 recipe: board target, preset, shield,
   │                                                           snippets, sysbuild options, flashmap
   ├────────────────────────▶ flashmap overlay                  memory map copied into the bundle
   └────────────────────────▶ default.rmbc                      factory-default keymap blob
                                   │
                                   ▼  tools/recipe/build_from_json.py ──▶ west build ──▶ image(s)
```

The output is a **self-contained bundle**, not `<board>.overlay` + `<board>.conf`:
the controller board itself is never generated, it is data (below). The bundle is
passed as `-DBOARD_ROOT=<bundle>`, so a build needs nothing from the firmware tree
but the app and `build_from_json.py` (one `west build` per image in `build.json`).

Board data has four layers, kept in the `Remappr/boards` repo (west module
`remappr_boards`); only bench-rig wiring stays in the firmware (`tests/rigs/`):

| Layer | Folder | Says |
|---|---|---|
| SoC | `socs/<vendor>/<family>/` | the chip: pin naming, USB endpoints, flash, WS2812 timings, ROM bootloader |
| Part | `parts/<category>/` | reusable component presets (`ws2812b`, `ec11`, `pmw3360`) |
| Controller | `controllers/<vendor>/<board>/` | a reusable dev board or module: SoC, Zephyr target, pin labels, fixed LEDs/buttons, bootloader, memory maps |
| Device | `devices/<maker>/<device>/device.json` | a product: standalone, no `$ref`; hardware plus `communication` |
| Bench rig | firmware `tests/rigs/` | how the bench is wired (node-bus USART, coproc SPIS, sim overlays) |

`communication` declares how a device talks, never who it talks to: `nodeBus`
(`role` main/follower, `transport` `usart` falling back to `uart` on chips with no
USART), `wireless` (`protocols`, `role: receiver` for a dongle, `coproc` for a
companion radio MCU on the same board) and, for a split, `split`/`sides`. A
standalone dongle, a modular node (numpad, trackball) and a split with extra nodes
are each their own `device.json`; pairing is decided at runtime. A device with a
`coproc` or a split emits one shield per image and one `images[]` entry each.

At runtime the app still pushes an RMBC blob to remap live (§8.4); the generated
default is just the power-on state. The generator + engine are MCU-agnostic (STM32U5
today; nRF52/nRF54; **ESP32 a planned target**).

## 0.7 Universal — any node with inputs

This is **not keyboard-only.** A mouse, joystick, or audio node has buttons (and
encoders/sliders) too — some emit standard HID, some do custom things — so the same
`positions → actions → layers` DSL applies to every personality. The spine already
exists in-tree:

- **Shared engine** (`lib/behavior`) — pure position→action dispatch, no personality
  knowledge; any node app instantiates one.
- **Universal action namespace** (`lib/action`, `enum remappr_action_kind`): `NONE,
  KEYBOARD, CONSUMER, POINTER, SYSTEM, OUTPUT, LIGHTING`, with **reserved `GAMEPAD`
  (16–23) and `AUDIO` (24–31)** blocks for joystick/audio nodes. `struct
  remappr_action` is the 8-byte blob record — one wire format for every kind.
  Kind 7 `DEVICE` (the device's own settings: DPI stages, sniper) followed
  ([input-layout plan](../plans/input-layout-joystick-plan.md) §3), then the first
  gamepad kinds: 16 `GAMEPAD_BUTTON`, 17 `GAMEPAD_HAT`, 18 `GAMEPAD_AXIS`
  (§4; 19–23 stay reserved).
- **Capability gate** (`remappr_personality_can_emit(personality, caps, kind)`) — a
  node can emit a kind when its image has the function (keyboard, consumer,
  pointer, gamepad) or service (output, lighting, device, system) and a route for
  it. The personality does not limit it, except RECOVERY (a minimal keyboard). A
  mouse or joystick button bound to anything else keeps its native function.
- **Personality adapter** (`subsys/remappr/personality`) — routes resolved actions to
  the node's output sink; one per image, personality-agnostic.

So a button binds **any** action the node can emit: a mouse side-button → `&key RK_C`
(HID keyboard, composite report), `&mouse …` (HID pointer), `&macro_…`, or a custom
`&system`/DPI verb. "Custom vs HID" is just the action **kind**; the §5.2 registry
spans both. Universal in this DSL: `placement` (every device has a physical control
layout to render), `actions` + registry, `layers`, `max-layers`, and the control
verbs `GET_KEY_LAYOUT` / `GET_KEYMAP_BOUNDS` / layer ops — served by **any
input-bearing personality**, not only KEYBOARD.

**Gaps to make it universal in practice (not just by design):**
1. Only `keyboard_node` wires the engine + adapter + DSL today; mouse/joystick/audio
   apps must instantiate the same shared input layer for their buttons.
2. Widen `can_emit` + add composite HID per node so a node's buttons emit every kind
   it has an interface for (e.g. a mouse that also sends keyboard/consumer).
3. Implement the reserved `AUDIO` kinds (Phase H) for audio nodes (the
   `GAMEPAD` button/hat/axis kinds landed with the joystick, input-layout plan §4).
4. Make the layout/keymap/layer control verbs personality-neutral — reconsider the
   KEYBOARD-namespace home of `GET_KEY_LAYOUT` (0x43); a device-class-agnostic layout
   verb fits COMMON or a shared INPUT namespace.

---

## 1. Goals

1. **One source per board** — matrix wiring, per-key behavior, physical geometry in
   one `keymap` node; no parallel arrays that desync (replaces §2).
2. **Minimal to type** — a default key is `KEY()`; positions auto-fill on a grid;
   size/rotation are written only when they differ from default. Each key is
   enclosed and easy to pinpoint.
3. **Looks like the real device** — both arrays laid out row-by-row to mirror the
   physical board.
4. **Complete action catalog** — every behavior the engine has today, plus every
   feature worth having later, lives under `actions` (§5.2); unbuilt ones carry a
   `TODO`.
5. **Config-mandate aligned** ([[universal-config-driven-mandate]]: overlay now,
   JSON→RMBC later) — `actions` are the power-on default keymap; the app can still
   push an RMBC blob at runtime to override (§8.4). DT default + blob override
   coexist.

### Non-goals
- Not replacing the RMBC blob / dual-slot store (app-push path unchanged).
- Not a runtime format — compile-time devicetree. The host learns the live layout
  over `GET_KEY_LAYOUT` (§6.5), not by parsing DTS.

---

## 2. Current state (what this replaces)

Three coupled nodes (see `boards/shields/*/`): a `gpio-kbd-matrix` with a nested
`input-keymap` (matrix cell → input code), a `remappr,keymap` (input code →
position + four parallel `key-*` arrays), and firmware glue matching them by code.
Problems: the matrix table and the code list must agree in lockstep; the four
geometry arrays must stay index-aligned; and **there is no key size** (every key
renders 1u). This DSL fixes all three.

---

## 3. Target node structure

One `keymap` node. `actions` is per-layer (child nodes); `placement` is shared
geometry; `wiring` ties matrix cells to positions. Position index is the **single
ordering**: `actions[i]`, `placement[i]`, and `wiring[i]` all describe key `i`.

```dts
#include <dt-bindings/remappr/keys.h>
#include <dt-bindings/remappr/layout.h>

/ {
    keymap: keymap {
        compatible = "remappr,keymap";
        scan = <&kbd_matrix>;          /* Phase 3; see §7 */
        extra-inputs = <&user_btn>;     /* off-matrix inputs: buttons/encoders/sliders */
        columns = <4>;                  /* grid width for KEY() auto-placement */
        max-layers = <2>;               /* engine layer capacity, user-set (§5.4) */

        wiring =                         /* Phase 3; (row,col) -> position */
            CELL(0,0) CELL(0,1) CELL(0,2),
            … ;

        placement =                      /* Array 2 — geometry, §6 */
            KEY() KEY() KEY(), … ;

        /* Layers can live in their own file to keep the overlay small: */
        #include "numpad-layers.dtsi"    /* defines layer_0 { actions = …; } … */
    };
};
```

`max-layers` is the engine's layer **capacity** (§5.4). A board may define fewer
`layer_*` children than `max-layers`; undefined layers are implicitly all-`&pass`.
Each defined layer holds one entry per position. The layer nodes may be `#include`d
from a separate `.dtsi` so the overlay stays short.

---

## 4. Vocabulary at a glance

| role | name | replaces (NOT used) |
|---|---|---|
| per-layer behavior array | `actions` | ~~bindings~~ / ~~keymap~~ |
| geometry array | `placement` | ~~keys~~ / ~~layout~~ |
| key entry macro | `KEY(…)` | — |
| layer node | `layer_0`, `layer_1`, … | — |
| matrix-cell macro | `CELL(row, col)` | ~~RC~~ / ~~MATRIX_KEY~~ |
| matrix array | `wiring` | ~~matrix-transform map~~ |
| empty grid slot | `GAP` | — |
| keycode prefix | `RK_…` | ~~KC_~~ / bare |
| modifier mask | `RK_LCTRL` … | ~~MOD_~~ |

---

## 5. Array 1 — `actions` (what each key does)

### 5.1 Form
A devicetree phandle-array: `&name param…`. Each action is a DT node with
`#action-cells`; `&name P1 P2` expands to phandle + cells. Whitespace mirrors the
board.

```dts
layer_0 {
    actions =
        <&key RK_KP7  &key RK_KP8  &key RK_KP9  &key RK_KPMINUS>,
        <&key RK_KP4  &key RK_KP5  &key RK_KP6  &key RK_KPPLUS >,
        <&key RK_KP1  &key RK_KP2  &key RK_KP3                 >,
        <&key RK_KP0           &key RK_KPDOT  &layertap 1 RK_KPENTER>;
};
```

### 5.2 Action catalog — the single registry
This catalog is the **one place** an action is defined (§0.5): the same names/enum
back the JSON schema, the devicetree `actions`, the RMBC blob, and the engine
`struct remappr_behavior`. Add a feature here once; all four reuse it. Each action
resolves to a `remappr_action_kind` (keyboard/consumer/pointer/system/output/
lighting/gamepad/audio, §0.7); whether a given node may *emit* it is gated by
`can_emit(personality, kind)` — so this one catalog serves every personality, with
each node lighting up the subset it has interfaces for. **Status**:
`[have]` = engine supports it today (`enum remappr_behavior_type` or an existing
subsystem); `[partial]` = exists but limited; `[TODO]` = name reserved, not built. `MODS`=modifier mask, `K`=keycode
(§5.3), `L`=layer index. Composite refs (`&…_<name>`) point at nodes in §5.5.

#### A. Keys & modifiers
| action | does | status |
|---|---|---|
| `&key K` | press a keycode (K may be a modifier) | **have** (`BH_KEY`) |
| `&mods MODS K` | hold MODS while tapping K (one-slot chord) | **have** (`BH_KEY_MODS`) |
| `&pass` | fall through to the layer below | **have** (`BH_TRANS`) |
| `&block` | swallow; nothing, no fall-through | **have** (`BH_NONE`) |
| `&consumer RC_*` | Consumer-page media key (Volume, Play/Pause, …) | **have** (`BH_CONSUMER` + consumer-control HID iface; press asserts the usage, release sends 0) |

#### B. Layers
| action | does | status |
|---|---|---|
| `&momentary L` | hold layer L while pressed | **have** (`BH_MOMENTARY`) |
| `&setbase L` | switch the base layer to L | **have** (`BH_TO`) |
| `&togglelayer L` | toggle layer L on/off | **have** (`BH_TOGGLE_LAYER`) |
| `&layertap L K` | tap = K, hold = momentary L | **have** (`BH_LAYER_TAP`) |
| `&stickylayer L` | next key fires on L (one-shot) | **have** (`BH_STICKY_LAYER`) |
| `&layermod L MODS` | momentary L with MODS held | **have** (`BH_LAYER_MOD`) |
| `&taptoggle L` | tap = toggle L, hold = momentary L | **have** (`BH_LAYER_TAP_TOGGLE`; tap-count 1) |
| `&setbasesaved L` | set base layer, persist across reboot | **have** (`BH_TO_SAVED` + persist cb) |
| `&layerlock` | pin the current top layer until re-pressed | **have** (`BH_LAYER_LOCK`) |
| `&autolayer L` | (pointer) temp layer while mouse active | **have** (`BH_AUTO_LAYER` + `remappr_engine_pointer_active`) |

#### C. Tap-hold & one-shot
| action | does | status |
|---|---|---|
| `&modtap MODS K` | tap = K, hold = MODS | **have** (`BH_MOD_TAP`) |
| `&stickymod MODS` | next key gets MODS (one-shot) | **have** (`BH_STICKY_MOD`) |
| `&autoshift MODS K` | tap = K, hold past term = MODS+K | **have** (`BH_AUTO_SHIFT`) |
| `&tunetapterm MS` | live-tune the tap/hold threshold | **have** (`BH_TUNE_TERM`; runtime override) |

Tap-hold tuning (term, flavor, quick-tap, prior-idle) lives on the behavior node,
§5.6. **Positional-hold** is wired: add `hold-trigger-key-positions = <p…>` to a
tap-hold node and only an interrupting key at one of those engine positions counts
toward the hold (absent => every key counts). §28.

#### D. Composite & text
| action | does | status |
|---|---|---|
| `&multitap_<n>` | different result by tap count | **have** (`BH_TAP_DANCE`, node §5.5) |
| `&modswap_<n>` | pick a variant by held mods (e.g. Shift→`,`) | **have** (`BH_MOD_MORPH`, node §5.5) |
| `&macro_<n>` | play a fixed behavior sequence | **have** (`BH_MACRO`, node §5.5; `&mtap`/`&mpress`/`&mrelease`/`&mwait`/`&mpause` step ops, `<&macro_x>` calls; `REMAPPR_MACRO()` helper) |
| `&repeat` | re-emit the last key+mods | **have** (`BH_KEY_REPEAT`) |
| `&altrepeat` | emit the "reverse" of the last key | **have** (`BH_ALT_REPEAT`; directional pairs) |
| `&keylock K` | latch K down until re-tapped | **have** (`BH_KEY_TOGGLE`) |
| `&type "…"` | type a literal string | **have** (`remappr,type` → macro; printable ASCII) |
| `&recordmacro N` / `&playmacro N` | record/replay at runtime | **have** (`BH_MACRO_RECORD`/`_PLAY`; keystroke recorder) |

Keymap-level (whole-board nodes, not per-key `&actions`), both already supported:
**chords** (multi-key → action, `remappr_combo`) and **conditional layers** (two
layers held → a third, `remappr_conditional`). **Key overrides** (remap a mod+key
chord to another output) also exist as a table. Defined as nodes like §5.5.

#### E. Smart input
| action | does | status |
|---|---|---|
| `&capsword` | auto-shift letters until a word break | **have** (`BH_CAPS_WORD`) |
| `&leader MS` | start a leader sequence (window MS) | **have** (`BH_LEADER`) |
| `&autocorrect ACT` | on-device typo correction | **have** (`BH_AUTOCORRECT`; toggle + state hook, corrector module deferred) |
| `&unicode CP` | emit a Unicode codepoint | **have** (`BH_UNICODE`; BMP via input-method callback) |

#### F. Pointer / mouse
| action | does | status |
|---|---|---|
| `&mouse OP` | mouse op (button/move/scroll), one verb | **have** (`BH_MOUSE` + lib/mouse; `&mouse RMS_* RMB_/RMD_*` token §5.2) |
| `&mousebtn BTN` / `&mousemove DIR` / `&mousescroll DIR` | granular split | **have** (DSL sugar → `&mouse` with op fixed; RMB_*/RMD_*) |
| `&dragscroll` | pointer motion → scroll while held | **have** (DSL sugar → `&mouse` DRAGSCROLL op) |
| (`&autolayer`, §B) | mouse motion → temp mouse layer | TODO |

Physical pointing-device drivers (trackball/trackpad) are a separate hardware track.

#### G. Lighting
| action | does | status |
|---|---|---|
| `&light ACT` | RGB on/off/hue/sat/bri/effect/speed | **have** (`BH_LIGHTING` + lib/rgb; `&light RL_* RLT_*` token §5.2, `hue`/`sat`/`val` props for RL_COLOR) |
| `&backlight ACT` | single-color brightness | **have** (DSL sugar → `&light` target=BACKLIGHT) |
| `&ledmatrix ACT` | per-key monochrome matrix | **have** (DSL sugar → `&light` target=PER_KEY) |
| `&indicator ACT` | lock-state / status LEDs | **have** (DSL sugar → `&light` target=INDICATOR) |

#### H. Output / connectivity
| action | does | status |
|---|---|---|
| `&output ROUTE` | choose USB / BLE / 2.4 GHz | **have** (`BH_OUTPUT`; `&output RO_*` token §5.2) |
| `&profile CMD` | select/clear a host profile slot | **have** (profile slots) |

#### I. System / device
| action | does | status |
|---|---|---|
| `&system ACT` | reset / bootloader / device action | **have** (`BH_SYSTEM`) |
| `&extpower` | toggle VCC to peripherals | **have** (DSL sugar → `&system` EXT_POWER_TOGGLE; app wires the GPIO) |
| `&softoff` | enter off state | **have** (DSL sugar → `&system` SOFT_OFF) |
| `&nkro` | toggle N-key rollover | **have** (DSL sugar → `&system` NKRO_TOGGLE; app flips report mode) |
| `&guilock ACT` | disable the GUI/Win key (gaming) | **have** (`BH_GUI_LOCK`; masks LGUI/RGUI) |
| `&secure ACT` | lock input until unlocked | **have** (`BH_SECURE`; swallows input) |
| `&swapkeys` | runtime key-position swaps (Caps↔Ctrl…) | **have** (DSL sugar → `&system` SWAP_KEYS) |
| `&cleareeprom` / `&debug` | maintenance | **have** (DSL sugar → `&system` CLEAR_STORAGE / DEBUG_TOGGLE) |

#### J. Hardware peripherals (mostly device-wide, some have keys)
All bound as DSL sugar that lowers to **`BH_PERIPHERAL`** (kind + code → the
peripheral callback): `&encoder GO`, `&dipswitch CODE`, `&haptic ACT`,
`&audio ACT`, `&joystick BTN`, `&midi CODE`, `&steno CODE`, `&sequencer CODE`,
`&wpm`, `&rawhid CODE`. Only **`&haptic`** has a driver: on a keyboard built
with the haptic service it fires effect `ACT` (`enum remappr_haptic_effect`) at
full intensity, cluster-wide. The keyboard refuses at VALIDATE a config that
binds any other kind, or `&haptic` on a build without the haptic service
(audit 2026-11 E #34), so no key silently does nothing; the tokens stay for the
day each gets a driver (audio and MIDI are on the Later roadmap). A joystick / audio *personality* node instead emits the
reserved GAMEPAD / AUDIO action kinds (§0.7). Displays (OLED/LCD) and OS-detection
are device features with no key.

> Split-keyboard actions are intentionally absent — the node system covers
> multi-part keyboards.

### 5.3 Keycodes (`dt-bindings/remappr/keys.h`)
`RK_<name>` per the **USB HID Usage Tables** (keyboard/keypad page 0x07; reference:
`https://usb.org/sites/default/files/hut1_7.pdf`). Values equal the engine HID
usages `input_to_hid_code()` already produces. Ship the codes used today
(`RK_A`…`RK_Z`, `RK_0`…`RK_9`, `RK_KP0`…`RK_KP9`, `RK_KPPLUS`, `RK_KPMINUS`,
`RK_KPENTER`, `RK_KPDOT`, `RK_ENTER`, nav/F-keys, mods `RK_LCTRL`/`RK_LSHIFT`/
`RK_LALT`/`RK_LGUI` + right-hand); the full page is filled in incrementally (a
`TODO` table in the header lists the unstamped usages). `MODS` masks reuse the
modifier `RK_*` names OR'd together. `RK_*` is the **only** keycode namespace — `INPUT_KEY_*`
is dropped from the keymap once the matrix maps to positions by index (§7, P3), and
`input_to_hid_code()` retires because actions already carry the HID usage.

### 5.4 Layers & `max-layers`
`max-layers = <N>` on the keymap node is the engine's layer **capacity** — the
firmware sizes `eng_cells[max-layers × positions]`. Define only the layers you use as
`layer_0`…`layer_M` (`M < N`); any layer index `< N` with no node is implicitly
all-`&pass`. Each defined layer holds one entry per position. Layer 0 is base.
`&momentary`/`&layertap`/`&setbase`/`&togglelayer`/`&stickylayer` reference layers by
index (must be `< max-layers`). A defined layer whose count ≠ position count is a
build error.

**App interaction (important constraint):** `max-layers` is **compile-time** — it sets
how many layers the firmware can hold. The remappr app changes the *contents* of
layers (and which are used) by pushing an RMBC blob, but only up to `max-layers`;
needing **more** layers than `max-layers` requires a reflash. The app learns the
ceiling from **`GET_KEYMAP_BOUNDS`** (RUCP KEYBOARD 0x42 — reserved in §5.3, to be
implemented): `{u8 max_layers, u8 active_layers, u16 num_positions}`. So "configurable
in the app" = the app fills/edits layers within the compiled `max-layers` budget.

### 5.5 Composite definitions (nodes)
Composites are nodes referenced by phandle; they fill the engine `subs[]` / `macros[]`
pools.

```dts
/ {
    actions {
        multitap_cx: multitap_cx {
            compatible = "remappr,multitap";
            term-ms = <200>;
            steps = <&key RK_C>, <&key RK_X>;       /* 1 tap=C, 2 taps=X */
        };
        modswap_dot: modswap_dot {
            compatible = "remappr,modswap";
            mods = <RK_LSHIFT>;
            normal = <&key RK_KPDOT>;
            swapped = <&key RK_KPCOMMA>;              /* Shift+. -> , */
        };
        macro_hi: macro_hi {
            compatible = "remappr,macro";
            steps = <&key RK_H &key RK_I>;
        };
    };
};
```

**Macro step ops (§5.2-D):** a macro `steps` entry is a bare `&key` (tapped) or a
macro-step token for explicit control — `&mtap U`, `&mpress U`, `&mrelease U`,
`&mwait MS`, `&mpause` — e.g. `steps = <&mpress RK_LCTRL>, <&mtap RK_C>, <&mrelease RK_LCTRL>, <&mwait 30>;`.
`&mpause` takes no cell: the macro holds there until its key is released, so
`<&mpress RK_LSHIFT>, <&mpause>, <&mrelease RK_LSHIFT>` holds Shift for as long as
the key is down (it runs straight through when the key already lifted). The node
is dropped from the devicetree unless a macro references it.

**Calls:** a step naming another macro, `<&macro_x>` or `<&type_x>`, plays that
macro inline and then goes on; the default step gap and tap time apply to its
steps as to the caller's, and what it still holds is released when the outermost
macro ends. A calling B is one nested call; `CONFIG_REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH`
(default 4, so five macros in a chain) is the most an image plays. The build fails
on a call cycle or a deeper chain (`tools/behaviors/check_keymap.py`), and 0 builds
calls out:

```dts
REMAPPR_MACRO(macro_sig, &key RK_ENTER, &type_name, &key RK_ENTER)
REMAPPR_TEXT(type_name, "Sam")
```

**Helpers:** `<remappr/behavior-tokens.dtsi>` also brings
`dts/remappr/behavior-helpers.h`, one line per composite node. Each helper is a
whole root-node fragment, so it goes at the top level of the overlay, outside any
`/ { … };`. Steps are comma-separated, one `<…>` group each, and the expansion is
exactly the hand-written node:

```dts
REMAPPR_MACRO(macro_copy, &mpress RK_LCTRL, &mtap RK_C, &mrelease RK_LCTRL, &mwait 30)
REMAPPR_MACRO(macro_hi, &key RK_H &key RK_I)        /* one group, two steps */
REMAPPR_TEXT(type_hi, "hi there")                   /* remappr,type */
REMAPPR_MULTITAP(multitap_cx, 200, &key RK_C, &key RK_X)
REMAPPR_MODSWAP(modswap_dot, RK_LSHIFT, &key RK_KPDOT, &key RK_KPCOMMA)
```

**Nested composites:** a tap-dance step or a mod-morph variant may itself be a
composite (`&macro_…`, `&multitap_…`, `&modswap_…`); the engine recurses at run
time. Definition order is free (links resolve in a second pass). Authors must not
form a reference cycle.

### 5.6 Tap-hold tuning
Default `&modtap`/`&layertap`/`&autoshift` use the keymap defaults. A custom-tuned
instance is a named node filling the per-behavior fields (`term-ms`, `quick-tap-ms`,
`prior-idle-ms`, `flavor`, positional-hold `trigger-positions`):

```dts
actions {
    modtap_fast: modtap_fast {
        compatible = "remappr,modtap";
        term-ms = <150>;
        flavor = "balanced";            /* -> enum remappr_th_flavor */
    };
};
```

---

## 6. Array 2 — `placement` (where each key sits + its size)

### 6.1 Auto-placement
`columns = <N>` sets a grid. A bare `KEY()` drops the key at the running cursor
(`x = col`, `y = row`) and advances. Mechanism: `KEY(…)` expands to `<&at …>` — a
hidden 0-cell `&at` marker leads every key so an *empty* `KEY()` is still a countable
array element. The firmware walks the flat phandle list, starting a new key at each
`&at` and applying the override tokens that follow.

**Holes are handled for you.** For a left-aligned board with uneven rows (this numpad
is `3,3,4,4`), give per-row counts and the firmware wraps each row left-aligned — no
hole markers to type:

```dts
columns = <4>;
rows = <3 3 4 4>;          /* keys per row; cursor wraps per this, x resets to 0 */
placement =
    KEY() KEY() KEY()                /* row 0 (3) */
    KEY() KEY() KEY()                /* row 1 (3) */
    KEY() KEY() KEY() KEY()          /* row 2 (4) */
    KEY() KEY() KEY() KEY();         /* row 3 (4) */
```

Without `rows`, the grid is a plain `columns`-wide wrap; a `GAP` (`= <&skip>`) is the
**optional** explicit hole marker, useful only when you want the source to mirror a
holey grid visually. At Phase 3 the holes are derived from `wiring` (the matrix knows
which cells exist), so neither `rows` nor `GAP` is needed once matrix-unified.

### 6.2 Overrides (named, defaults omitted)
`KEY(…)` takes named override tokens after its hidden `&at` marker; omit a token =
default (size 1u, rotation 0, origin = key centre). An explicit `&x`/`&y` overrides
the auto-cursor position for that key (and reseeds the cursor):

```dts
KEY()                       /* auto-placed 1u key                         */
KEY(&x 4 &y 0)              /* explicit position (the offset USER button)  */
KEY(&w 2)                   /* auto-placed, 2u wide                        */
KEY(&h 2)                   /* 2u tall                                     */
KEY(&rot 15)                /* rotated 15°                                 */
KEY(&x 3 &y 1 &w 2 &rot 15) /* explicit, wide, rotated                     */
```

Tokens: `&x &y &w &h &rot &rotx &roty`. Values are whole key-units (`&w 2` = 2.0u)
and whole degrees; the firmware scales to centi-units for the wire (§6.4). DT cells
are integers, so there is no `u` suffix — `2` means 2u. Fractional staggers use a
centi-unit token `&xc/&yc` (TODO; a numpad grid needs none).

### 6.3 Convenience macros (wrap `KEY`, never duplicate it)
`KEY` is the one primitive (hidden `&at` marker + override tokens); the rest are
sugar **defined in terms of `KEY`**, so there is a single implementation:

```c
#define KEY(...)     <&at __VA_ARGS__>     /* &at = hidden per-key marker */
#define GAP          <&skip>              /* advance cursor, place nothing */
#define KW(w)        KEY(&w (w))
#define KH(h)        KEY(&h (h))
#define KWH(w,h)     KEY(&w (w) &h (h))
#define KR(r)        KEY(&rot (r))
#define KRO(r,rx,ry) KEY(&rot (r) &rotx (rx) &roty (ry))
```

### 6.4 Units & origin
Distance: centi-keyunit on the wire (1.0u = 100), whole-u in macro args. Rotation:
centi-degree on the wire (90° = 9000), whole degrees in args; clockwise positive;
origin (rx,ry) default = key centre. Origin point = **top-left** of the keycap.

### 6.5 `GET_KEY_LAYOUT` wire change (RUCP §5.3)
The shipped verb (`f776ba7`) sends `{u16 input_code, x, y, rotation}` — centre, no
size, no pivot. To carry size **and the rotation origin** (so the app draws rotated
keys about the right pivot), the per-key entry widens to 16 B:

```
old (8 B):  u16 input_code | u16 x_centre | u16 y_centre | u16 rotation
new (16 B): u16 keycode | u16 x | u16 y | u16 w | u16 h | u16 rot | u16 rotx | u16 roty
            (x/y = top-left; x/y/w/h/rotx/roty centi-keyunit; rot centi-degree;
             rotx/roty = pivot, = key centre when not overridden)
```

`keycode` is now an `RK_*` HID usage (one namespace, §5.3), not `INPUT_KEY_*`.
`REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN` 8→16; chunk fit 5→2 keys/frame (still
chunked, never fragments). Pre-push, no compat cost — host `get-layout` parser +
RUCP spec §5.3 update with it.

---

## 7. Matrix unification (Phase 3)

Map matrix cells straight to positions in the keymap node, dropping the separate
input-keymap and the firmware code→position match:

```dts
columns = <4>;
wiring =
    CELL(0,0) CELL(0,1) CELL(0,2) GAP,     /* position 0..2 ; one hole */
    CELL(1,0) CELL(1,1) CELL(1,2) GAP,
    CELL(2,0) CELL(2,1) CELL(2,2) CELL(2,3),
    CELL(3,0) CELL(3,1) CELL(3,2) CELL(3,3);
```

`CELL(row,col)` is the matrix intersection; its ordinal is the position; `GAP` skips
an unpopulated intersection. **Zephyr wrinkle:** `gpio-kbd-matrix` is a Zephyr input
driver and must emit events with codes. Resolve at Phase 3 by **generating** the
`input-keymap` table from `wiring` at build time (`code = position index`, so
code→position is identity) — least churn, proven scan path kept.

---

## 8. Worked example — this board

The real board: a 4×4 **matrix**, 14 switches in left-aligned rows `1 2 3 / q w e /
a s d f / z x c v`, **plus** the onboard USER button (which is **not** part of the
matrix — a separate GPIO input). 15 positions total: the 14 matrix keys (auto-placed
via `rows`), then the USER button placed explicitly off to the right. No 2u keys on
the real board, so the USER button carries a **2u render-test width** to confirm the
app draws dimensions.

```dts
#include <dt-bindings/remappr/keys.h>
#include <dt-bindings/remappr/layout.h>

/ {
    keymap: keymap {
        compatible = "remappr,keymap";
        scan = <&kbd_matrix>;          /* the 4×4 numpad matrix          */
        extra-inputs = <&user_btn>;     /* off-matrix onboard button       */
        columns = <4>;
        rows = <3 3 4 4>;               /* 14 matrix keys, left-aligned    */
        max-layers = <2>;

        placement =
            KEY() KEY() KEY()                 /* 1 2 3            */
            KEY() KEY() KEY()                 /* q w e            */
            KEY() KEY() KEY() KEY()           /* a s d f          */
            KEY() KEY() KEY() KEY()           /* z x c v          */
            KEY(&x 5 &y 0 &w 2);              /* USER btn: off-grid, 2u wide (render test) */

        /* layer_0 (and any others) #included to keep this short — shown inline: */
        layer_0 {
            actions =
                <&key RK_1 &key RK_2 &key RK_3>,
                <&key RK_Q &key RK_W &key RK_E>,
                <&key RK_A &key RK_S &key RK_D &key RK_F>,
                <&key RK_Z &key RK_X &key RK_C &key RK_V>,
                <&momentary 1>;               /* USER button = hold layer 1 */
        };
        /* layers 1..3 within max-layers are optional; undefined = all &pass */
    };
};
```

---

## 9. Firmware impact

- **Bindings** (`dts/bindings/`): rewrite `remappr,keymap.yaml` (scan, columns,
  wiring, child `layer_*` with `actions` phandle-array, `placement` phandle-array);
  add `remappr,key-attr` (the `&at`/`&skip` markers + `&x/&y/&w/&h/&rot/&rotx/&roty`
  tokens), one binding per
  action family (`#action-cells` per §5.2), and `remappr,multitap` / `modswap` /
  `macro`.
- **Headers**: `dt-bindings/remappr/keys.h` (RK_* + HID-table TODO), `layout.h`
  (`KEY`/`KW`/`KH`/`KWH`/`KR`/`KRO`/`GAP`/`CELL`).
- **main.c**: `placement[]` from the geometry array (cursor + `rows` + overrides →
  x/y/w/h/rot); `eng_cells[max-layers × positions]` sized from `max-layers`; `actions`
  per `layer_*` → `eng_cells[]` (phandle → behavior family, cells → tap/hold),
  **replacing** the `input_to_hid_code()` seeding, undefined layers = `&pass`;
  `extra-inputs` (buttons/encoders/sliders) appended to the position space after the
  matrix keys; (P3) matrix → position by index — **`INPUT_KEY_*` drops out entirely**,
  `RK_*` HID usages are the one keycode namespace.
- **GET_KEY_LAYOUT**: 12-B entry (§6.5) — `control.h`, `h_key_layout`,
  `control_cli.py`, RUCP §5.3, control tests.
- **GET_KEYMAP_BOUNDS** (KEYBOARD 0x42, §5.4): `{u8 max_layers, u8 active_layers,
  u16 num_positions}` so the app learns the layer ceiling.
- **Blob coexistence** (§8.4): `actions` build the **default** keymap; a stored/
  app-pushed blob still overrides via `remappr_engine_set_keymap()`. DT = power-on
  default; blob = live remap.

---

## 10. Phasing

| Phase | Scope | Risk |
|---|---|---|
| **P1** | `placement` + auto-placement + `KEY`/`KW…` macros + dimensions; widen `GET_KEY_LAYOUT` to 12 B; render-test key | low — additive, behavior unchanged |
| **P2** | `actions` array (`&key`+0/1/2-cell behaviors) + `layer_*`; replace `input_to_hid_code` seeding; `keys.h` | medium — engine seeding rewrite |
| **P2.5** | composites (`&macro_*`/`&multitap_*`/`&modswap_*`) + tap-hold tuning nodes | medium |
| **P3** | `wiring` + `CELL`; generate input-keymap; drop code→position | medium — input path |
| **P4 (a–d)** | first §5.2 actions: `&output`/`&mouse`/`&light` tokens, positional-hold, macro step-ops, nested composites | **DONE** 2026-06-23 |
| **P4 (e–l)** | the **rest** of the §5.2 catalog (all remaining `TODO` verbs) | **DONE** 2026-06-24 |

P1 ships the dimension+position format for your numpad. P2+ layer on. In parallel,
the **JSON schema + generator** (§12) is its own track — the DT build below is its
emit target, so the two converge: hand-authored DT for bring-up now, generated DT
(from JSON) once the generator lands.

### Implementation status (2026-06-24) — what's done / what's not

**DONE — the entire §5.2 catalog (P1–P4l), committed + pushed on
`feat/m12-layer-verbs-perkey-rgb`, 810/810 native_sim, builds on native_sim +
nRF52840 + STM32U5 (signed) + nRF54LM20 (signed):**
- Every §5.2 action is `have`/dispatch — zero `TODO` rows. New 2026-06-24 (P4e–P4l):
  `&mousebtn/&mousemove/&mousescroll`, `&backlight`/`&ledmatrix`/`&indicator`,
  `&softoff`/`&extpower`/`&cleareeprom`/`&debug`/`&nkro`/`&swapkeys`, `&mods`,
  `&altrepeat`, `&layermod`/`&taptoggle`/`&layerlock`/`&setbasesaved`,
  `&guilock`/`&secure`/`&tunetapterm`, `&type`/`&unicode`/`&autocorrect`,
  `&dragscroll`/`&autolayer`/`&recordmacro`/`&playmacro`, and the §J peripherals
  (`&encoder/&dipswitch/&haptic/&audio/&joystick/&midi/&steno/&sequencer/&wpm/&rawhid`).
- **Two implementation tiers:** *sugar verbs* are parse-only **pseudo-RBH values in a
  `≥0x80` band** (`RBH_DSL_BASE`) lowered in `keymap_parse` to a canonical engine type
  (no engine change, never on the RMBC wire); *new behaviors* are real
  `REMAPPR_BH_*` enum entries (40 kinds today, 0..39) + dispatch + tests. `&type` lowers to a
  MACRO; `&<peripheral>` lower to one generic `BH_PERIPHERAL`.
- External-control encoding of the behavior types is documented in
  `docs/protocols/remappr-app-client-firmware-spec.md` §6.2 (written when there were 37;
  `BH_CONSUMER`, `BH_SYS_CTRL` and `BH_STICKY_KEY` came after — see
  `lib/behavior/include/remappr/behavior_table.h`).

**NOT done (out of the §5.2 DSL scope, tracked elsewhere):**
- **HW-visual proof** of the dispatch-only verbs (`&light`/`&mouse`/`&output`/
  `&backlight`/`&ledmatrix`/`&indicator`/`&dragscroll`, peripheral drivers, `&type`
  on real HW, `&autolayer` with a live pointer) — build/dispatch-verified only; needs
  RGB / USB-mouse / etc. on the bench (`docs/hil/*`, bench-test-checklist memory).
- **Heavyweight backends behind the new dispatch sinks:** full dynamic-macro fidelity
  (mods/timing — today it records key taps only) and the actual peripheral drivers
  (haptic/audio/midi/…). The behavior + callback path is complete; these are
  app-side / HW-gated follow-ups. (Done since: the autocorrect dictionary
  (TBL_AUTOCORRECT, proven on hardware) and per-OS `&unicode` emission (`2648e76`).)
- (Done since: blob-side positional-hold, TBL_POSHOLD, `56fe052`.)
- (Done since: the JSON schema and the app-side `remappr` compiler, in
  `remapprClientFirmware` `src/config/`; the app authors the whole surface.)

---

## 11. Decisions (all settled 2026-06-23)

- **JSON is the single source of truth**; the build generates overlay + conf + default
  blob (§0.5). The DT DSL is a generated target (+ hand-authorable for bring-up).
- **One vocabulary / registry** — §5.2 actions back JSON, DT, blob, and engine alike.
- **DT/JSON = factory default**; the app's RMBC blob is the live editor surface.
- Numpad = `1 2 3 / q w e / a s d f / z x c v`; USER button off-matrix (`extra-inputs`,
  position 15) carrying the 2u render-test.
- Action names §5.2 accepted; `columns`+`rows` auto-placement, optional `GAP`.
- `RK_*` is the **only** keycode namespace; `INPUT_KEY_*` dropped (P3). Generate the
  `RK_*` table from the HID usage page at build time.
- `max-layers` is **user-set, default 2**.
- `extra-inputs` generalizes to buttons/encoders/sliders.
- `GET_KEY_LAYOUT` entry → 16 B (adds w/h + rotation pivot rx/ry).
- MCU-agnostic; **ESP32** a planned bring-up target.

## 12. Next deliverable (the bigger program)

Spec the **JSON board schema** + the **generator** (JSON → overlay/conf/blob), since
JSON is now the source of truth. That schema mirrors this doc 1:1 (same action
registry, same layout tokens) and connects to the existing config-json pipeline
(docs/plans/remappr_firmware_architecture_plan.md §44; the missing `remappr` compiler target). The devicetree
build of P1–P3 below remains the bring-up path and the generator's emit target.
```
