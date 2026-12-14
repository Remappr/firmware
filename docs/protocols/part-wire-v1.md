# PART namespace v1 + TBL_PART (frozen 2026-10-22)

Inputs: user rulings 2026-10-22 — fold joystick shaping, matrix timing, mouse CPI range into part settings;
PART keeps ns id 0x0A (ns_version 0 → 1); exported board JSON carries saved part descriptors.
Base: today's SENSOR ns v0 (docs/plans/sensor-settings-plan.md §3/§4, control.h:821) and TBL_SENSOR (29).
All little-endian. Reads plaintext-open, must fit the 48-byte unsealed chunk (also over the dongle relay);
mutating verbs sealed, args ≤ 16 bytes.

## 0. Rules for the freeze

- Same ns id 0x0A, same opcodes 0x01–0x07, renamed SENSOR → PART. Manifest `ns_version` 1 = the layouts below.
- The client picks layouts by `ns_version`: 0 = today's (kept one release), 1 = this.
- Frozen in v1: every layout below. Allowed later without a bump: new verbs (0x09+), new registry ids
  (classes, settings, procedures, metrics, IO kinds), bytes appended after a reply's last field (readers stop at
  what they know, as the status `flags` byte did).
- Channel (`ch`): one part can carry N same units (6 analog axes, N LEDs). `ch` 0 = today's meaning, so a
  single-unit part never sees anything new. A setting flagged PER_CHANNEL has a value per channel; any other
  setting takes `ch` 0 only (ERR_ARG otherwise).

## 1. Verbs

| op | verb | arg | reply | change vs v0 |
|---|---|---|---|---|
| 0x01 | GET_PARTS | u8 first | u8 ver(=2), u8 total, u8 n, n × 22-B entry | entry +2 B |
| 0x02 | GET_SETTING | u8 part, u8 pos, [u8 ch] | u8 ver(=2), u8 id, u8 type, u8 flags, u8 unit, u8 ch, i32 value, i32 default, type tail, u8 name_len, name ≤ 12 | +ch in arg (absent = 0) and reply |
| 0x03 | SET_SETTING | u8 part, u8 id, u8 ch, i32 value | i32 applied | +ch (arg 6 → 7 B) |
| 0x04 | GET_PROCEDURE | u8 part, u8 pos | u8 ver, u8 id, u8 phases, u8 flags, u8 name_len, name | flags +bit1 PER_CHANNEL |
| 0x05 | RUN_PROCEDURE | u8 part, u8 id, u8 step, u8 ch | the status | +ch; steps +UNDO |
| 0x06 | GET_PROCEDURE_STATUS | u8 part, u8 id, [u8 ch] | u8 ver, u8 state, u8 phase, u16 progress, u16 total, u8 result, u8 flags | +ch in arg (absent = 0) |
| 0x07 | GET_METRICS | u8 part, [u8 ch] | u8 ver, u8 n, n × {u8 id, i32 value, i32 max} | +ch in arg (absent = 0) |
| 0x08 | GET_IO | u8 part, u8 first | u8 ver(=1), u8 total, u8 n, n × 8-B entry | **new** |
| 0x09 | GET_PROCEDURE_RESULT | u8 part, u8 id, u8 ch | u8 ver(=1), u8 n, n × {u8 setting_id, i32 value} | **new** |

### 0x01 GET_PARTS entry (22 B; two per reply = 3 + 44 = 47)
```
u8  index
u8  class          ; registry class (§3)
u16 model_id
u8  channels       ; NEW, ≥ 1
u8  settings       ; list lengths, as today
u8  procedures
u8  metrics
u8  io             ; NEW, GET_IO entries
u8  name_len
u8  name[≤ 12]
```

### 0x02 GET_SETTING
Same as v0 plus `ch`: arg `ch` says which channel's `value`/`default` to read (a non-PER_CHANNEL setting
answers for ch 0 whatever is asked). Reply carries `ch` back after `unit`. Biggest reply (INT): 6 + 8 + 12 +
1 + 12 = 39 B. New flag `REMAPPR_PART_FLAG_PER_CHANNEL` = bit 3.

### 0x05 RUN_PROCEDURE steps
BEGIN 0, NEXT 1, CANCEL 2, RESET 3 as today; **UNDO 4** = back to the result before the last NEXT-finish /
RESET / UNDO (the joystick's UNDO, generalised; kept until restart). `ch` 0xFF = every channel (a procedure
flagged PER_CHANNEL; the joystick's "axis 0xFF"). A procedure not flagged PER_CHANNEL takes ch 0 or 0xFF.

### 0x08 GET_IO entry (8 B; five per reply = 3 + 40 = 43)
What the part emits / accepts, so app + builder can draw any part generically (P7) and personalities bind by
part input, not REL/BTN code (P4 ingress).
```
u8  kind           ; bit7 = output; registry §3
u8  first_ch
u8  count          ; channels this entry covers
u8  flags          ; kind-specific bits 0..6; bit7 WAKE (any input kind): these channels wake the device
u16 a              ; kind-specific: ABS → bits of resolution, DISPLAY → width px, PIXELS → colour order
u16 b              ;                 DISPLAY → height px; an input with WAKE → worst wake latency ms; others 0
```
WAKE (added 2026-10-23, sleep-wake design) uses a bit and a field v1 already sent as 0, so a v1 reader that
ignores them is unaffected; no version bump.

### 0x09 GET_PROCEDURE_RESULT
What a finished procedure suggests for the part's own settings: the joystick FINISH reply (suggested
deadzones) generalised. `n × {setting_id, value}` for the asked channel; n = 0 when nothing measured. Up to 9
entries fit. The app offers "apply"; applying is a normal SET_SETTING. The stored raw result (calibration
min/centre/max, fuzz) is read as per-channel metrics (§3), not here.

## 2. TBL_PART (29, renamed from TBL_SENSOR)

```
(table frame version 2)
u16 count                  ; v1: u8 count + u8 reserved(0) → same bytes for count < 256
repeat count (8 B):
  u8  part
  u8  id
  u8  ch                   ; v1: low byte of u16 reserved (0) → ch 0
  u8  reserved (0)
  i32 value
```
- A v1 table is byte-identical to a v2 table with every `ch` = 0, so firmware reads both.
- The compiler writes **version 1 when every entry has ch 0** (firmware without P5 keeps reading it) and
  version 2 otherwise (older firmware refuses the table and keeps its defaults — the TBL_MOUSE rule).
- VALIDATE_CONFIG as today plus: `ch` < channels; `ch` ≠ 0 only for PER_CHANNEL; duplicate (part, id, ch)
  refused (ERR_BOUNDS).
- Value layering unchanged: built-in → devicetree defaults → TBL_PART → live SET until COMMIT. Devicetree
  needs a channel for per-channel defaults: keep `remappr,setting-defaults = <id value ...>` (ch 0) and add
  `remappr,channel-defaults = <ch id value ...>` (decision 2).

Rejected: a part-identity block (class + model per index) in the table header. A reordered part list is already
caught because each id is checked against that part's own setting list; not worth 4 B per part.

## 3. Registry additions (`include/dt-bindings/remappr/sensor.h` → `part.h`, append-only)

Classes (today 1–6): **7 BUTTONS, 8 LED_STRIP, 9 LED, 10 HAPTIC, 11 DISPLAY, 12 SLIDER, 13 BATTERY**.
Class 4 ANALOG = the AXES part (name kept on the wire, label "Axes").

Settings, 0x40–0x4F analog axes (all PER_CHANNEL):
| id | name | type |
|---|---|---|
| 0x40 | AXIS_INVERT | BOOL |
| 0x41 | AXIS_RADIAL | BOOL (pairs with the next channel as a stick) |
| 0x42 | AXIS_CURVE | ENUM (enum remappr_joy_curve codes) |
| 0x43 | DEADZONE_INNER | INT % 0..99 |
| 0x44 | DEADZONE_OUTER | INT % 0..99 (inner + outer < 100, checked at VALIDATE) |

Settings, 0x50–0x5F an output while the device sleeps (added 2026-10-23, sleep-wake design phase 2; new
registry ids, no version bump):
| id | name | type |
|---|---|---|
| 0x50 | SLEEP_MODE | ENUM: 0 OFF (default), 1 DIM, 2 ON. A part lists only the options its output can do (a GPIO LED: OFF, ON) |
| 0x51 | SLEEP_DIM_PCT | INT % 1..100, default 20: brightness in sleep when SLEEP_MODE = DIM |

Settings, 0x70-0x7F a display (added 2026-11-12, display part design §2; new registry ids, no version bump):
| id | name | type |
|---|---|---|
| 0x70 | BRIGHTNESS | INT % 1..100, default 100: the panel driver's brightness, else its contrast |
| 0x71 | INVERT | BOOL (ADVANCED): every pixel flipped |
| 0x72 | ROTATION | ENUM (ADVANCED): 0 = 0°, 1 = 90°, 2 = 180°, 3 = 270°, clockwise; drawn in software, so every driver |

Values a host pushes for the screens travel in their own HOST namespace 0x0B (ns_version 1, added
2026-11-12): GET_HOST_KEYS, sealed SET_HOST_VALUE / CLEAR_HOST_VALUES; layouts, types and the key registry in
`lib/host_values/include/remappr/host_values.h` (display part design §4).

What a display shows is config (meaning), not a part setting: TBL_DISPLAY (config table 31, version 1, added
2026-11-12) holds pages of widgets per DISPLAY part; layout and the value-source registry in
`include/remappr/screen.h` (display part design §3).

A Slider part (class 12, one per `remappr,slider` node) lists 0x30 Read period, 0x40 Invert and 0x45 DEADBAND
(INT steps 1..32 of 0..255), procedure 0x02 AXIS_CALIBRATION with two phases (1: slide end to end, NEXT; 2: let
go, NEXT after a second ends it; result u16 lo | u16 hi | u8 floor), metrics RAW / CAL_MIN / CAL_MAX / FUZZ, and
one GET_IO entry `{0x02 ABS, count 1, a = 8}`. The floor is the rest's jitter in 0..255 steps plus one (FUZZ
reads it): the slider gates with the larger of it and DEADBAND, which the calibration leaves alone. (Rest phase
+ floor added 2026-11-13; a 4-byte result from before loads with no floor.)
What a slider does is config: TBL_SLIDER (config table 32, version 1, added 2026-11-13; slider part design §4b),
`u16 count` then 10-byte entries `{u8 slider (rank among SLIDER parts), u8 layer (0xFF any), u8 kind (1 LEVEL,
2 STEPS), u8 arg (LEVEL target 1 rgb_brightness / 2 rgb_hue; STEPS count 1..100), u8 min, u8 max (LEVEL range,
min > max reversed; STEPS 0), u16 up_bh, u16 down_bh (STEPS BEHAVIOR indices, 0xFFFF none; LEVEL 0xFFFF)}`;
layout in `lib/config_blob/include/remappr/config_blob.h`. An exact-layer entry wins over an any-layer one; a slider with no
entry falls back to its devicetree `function`.

A Display part (one per `remappr,display` node, else the chosen `zephyr,display`) lists 0x70-0x72 and the
"In sleep" settings, and one GET_IO entry `{0x84 DISPLAY, ch 0, count 1, a = width px, b = height px}` (the
panel, before rotation).

Output parts: RGB (class 8 LED_STRIP) and Display (class 11) list both; Status LEDs (class 9 LED, a channel per
`remappr,status-led` node) list SLEEP_MODE PER_CHANNEL with OFF / ON. Also 0x33 SLEEP_SCAN_MS (MATRIX, INT ms,
phase 1): scan period while asleep.

Procedures: **0x02 AXIS_CALIBRATION** (PER_CHANNEL, HAS_RESULT). Phase 1 "sweep the stick to every edge"
(manual, NEXT ends), phase 2 "let it rest" (counts samples, ends itself = today's CENTRE + FINISH).
GET_PROCEDURE_RESULT → {0x43 inner, 0x44 outer}.

Metrics, 0x10–0x1F per channel: **0x10 RAW** (ADC count), **0x11 CAL_MIN, 0x12 CAL_CENTRE, 0x13 CAL_MAX,
0x14 FUZZ**.

IO kinds: inputs **0x01 KEY, 0x02 ABS, 0x03 REL, 0x04 SWITCH**; outputs **0x81 PIXELS, 0x82 LEVEL, 0x83 PULSE,
0x84 DISPLAY**.

## 4. What moves out of the personality tables (the fold)

| today | after P5 | legacy, one release |
|---|---|---|
| TBL_JOYSTICK v1 per input: flags (invert, radial), curve, inner_pct, outer_pct | AXES part settings 0x40–0x44 in TBL_PART | v1 still decoded; a field is used only when TBL_PART has no entry for that (part, id, ch) |
| TBL_JOYSTICK v1 per input: out_axis; hat_ways | stays (meaning) in **TBL_JOYSTICK v2**: `u8 hat_ways, u8 n, n × {u8 input, u8 out_axis}` | — |
| JOYSTICK ns 0x03 SET_DEADZONE, 0x04 CALIBRATE | PART SET_SETTING / RUN_PROCEDURE on the AXES part | served (bridged to part ops), not manifest-listed at JOYSTICK ns_version 1; dropped next release |
| JOYSTICK 0x02 SET_AXIS_MAP `axis, out_axis, flags` | `axis, out_axis` (flags byte ignored) | — |
| JOYSTICK 0x05 GET_AXIS_CONFIG (shaping + cal) | **ver 2**: `u8 ver, u8 hat_ways, u8 n, n × u8 out_axis` | ver 1 layout until dropped |
| JOYSTICK 0x01 GET_AXIS_STATE | unchanged, frozen (the live report view is the personality's) | — |
| TBL_LAYER tail: matrix_press/release_debounce_ms, matrix_poll_period_ms | MATRIX part settings 0x31/0x32/0x30 in TBL_PART | tail fields stay on the wire (fixed offsets); compiler writes 0 (= none), firmware uses a non-zero one only when TBL_PART has no entry |
| TBL_MOUSE cpi / DPI stages | unchanged: DPI is meaning; the range already comes from the part descriptor (RESOLUTION, PERSONALITY flag) | — |

JOYSTICK ns freezes at ns_version 1 together with PART.

## 5. Not wire, same step

- Storage: `remappr/joy/cal` and `remappr/sensor/<i>/<proc>` → `remappr/part/<i>/<ch>/<proc>`; migrated once at
  boot (read old when new absent, write new, delete old).
- Client: SensorApi → PartsApi, layouts by ns_version; generated registry from `part.h`.
- App: joystick deadzone/curve/invert/radial/calibration UI renders from the AXES part descriptor (same
  components as sensor settings, widened to channels).

## 6. Decisions (approved 2026-10-22)

1. GET_IO (0x08) and GET_PROCEDURE_RESULT (0x09) are part of v1.
2. TBL_PART is written as version 1 while every channel is 0, else 2. Per-channel devicetree defaults use
   `remappr,channel-defaults = <ch id value ...>`; `remappr,setting-defaults` stays `<id value ...>` and sets
   every channel of a PER_CHANNEL setting.
3. Legacy window = one release for TBL_JOYSTICK v1 shaping, JOYSTICK 0x03/0x04 and GET_AXIS_CONFIG v1.
4. Classes 7–13, axes settings 0x40–0x44, procedure 0x02, per-channel metrics 0x10–0x14, IO kinds as above.
5. HW re-verify after the joystick fold: mouse 12/12, joystick 9/9 (calibration through the dongle), keyboard rig.

## 7. Implementation notes

- C names keep the SENSOR prefix (`REMAPPR_SENSOR_*`, `TBL_SENSOR`, `remappr_control_sensor_ops`); the wire is
  the PART namespace. State per channel is sized by `CONFIG_REMAPPR_PART_CHANNELS_MAX` (default 1; an adapter
  whose parts carry channels raises it), so single-unit images pay nothing.
- A GET with no channel byte reads channel 0, so ns_version 0 hosts keep working on reads; SET_SETTING and
  RUN_PROCEDURE require the channel byte (7 and 4 bytes).
- The AXES part is `drivers/input/remappr_analog_axis_adapter.c` (one part per analog-axis node, its children
  the channels); any personality reads shaped values through `<remappr/part_axes.h>`. Its calibration
  procedure: BEGIN (sweep), NEXT (rest: centre taken), NEXT (finish). A board's own default the binding cannot
  carry (analog-axis is Zephyr's) is set before the parts settle with `remappr_axes_preset()` (a stick's inputs
  radial).
- Older tables become the parts' lowest config layer (`remappr_part_legacy_set`): TBL_JOYSTICK v1 shaping and
  TBL_LAYER's matrix tail. TBL_PART wins where it names the same (part, setting, channel).
- Deviation from §4, for the legacy window: GET_AXIS_CONFIG keeps its ver 1 layout (its shaping and calibration
  fields now read from the AXES part) and SET_AXIS_MAP still honours its flags, so a host that predates the
  PART namespace keeps working; JOYSTICK stays at ns_version 0 until those are dropped, when GET_AXIS_CONFIG
  becomes ver 2 and JOYSTICK freezes at 1. The joystick's calibration record (remappr/joy/cal) moves to the
  part once at boot.
- Matrix timing settings lost the PERSONALITY flag (now ADVANCED part settings a config sets in TBL_PART).
