<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Input layout, hardware capabilities, mouse actions and the joystick — plan v0.1

Status: **approved 2026-10-14. §1, §2, §3 and §4 built and on hardware (the
DK joystick, 2026-10-15). §7, the joystick over the radio, approved and built
2026-10-15; the rest of step 5 later.** Rulings: the layout
verb lives in a new INPUT namespace (0x09); `hw_caps` gains ANALOG_AXES (bit 17)
and HID_GAMEPAD (bit 24); DPI and sniper are a new action kind 7 `DEVICE`; on
the mouse an action binding wins and `button_map` covers the rest; the
joystick sends one fixed HID report. Feeds the app's device editor (every
device type: mouse, gamepad, flight stick), which today draws a generic layout
for anything that is not a keyboard.

Every wire change here is mirrored in the app's `protocol.ts` and in
`tools/control_cli.py`, with byte-locked goldens on both sides
([device-config-plan.md](device-config-plan.md), "wire-change rule"). Logic
lands in `lib/` with a `tests/<module>` suite first, `subsys/` glue next and
`app/` last ([CONTRIBUTING](../../CONTRIBUTING.md)).

## §0 Where things stand

- **Layout.** `KEYBOARD.GET_KEY_LAYOUT` (0x43) serves keys only: 16-byte
  entries `{u16 keycode, x, y, w, h, rot, rotx, roty}` in centi-units, with no
  input class. Its source, `remappr,keymap` `placement`, takes whole units only.
  A mouse or a joystick has no way to say where its controls are
  ([../protocols/keymap-dsl.md](../protocols/keymap-dsl.md) §0.7 gap #4).
- **Capabilities.** `hw_caps` in `GET_PERSONALITY_MAP` has 17 bits. The
  keyboard never sets ENCODERS or POINTER; the mouse and the dongle send 0.
  `remappr_board_caps()` reads the `remappr,capabilities` node, but nothing
  uses it.
- **Mouse.** Eight HID buttons from gpio-keys; `TBL_MOUSE` v2 `button_map[8]`
  remaps a button to another button or drops it. `MOUSE_NODE` may emit POINTER
  and OUTPUT actions only. The report-rate verbs (COMMON 0x52 / 0x53) are built
  but no image wires them.
- **Joystick.** Reserved ids only: personality slots 5..15, namespace 0x03 with
  no handler, action kinds 16..23 unnamed. No HID gamepad descriptor, no axis
  binding. [RUCP](../protocols/universal-request-response-protocol.md) §5.5 names four verbs
  with no opcodes or payloads, "provisional behind `proto_minor`", which no
  frame defines.
- **Table ids** are used up to 26; 27 is promised to `TBL_UPDATE` (the
  firmware-update draft plan). New tables start at 28.

## §1 Hardware capabilities on every image

- One helper, `remappr_caps_runtime(features)`: the board's devicetree
  capabilities (`remappr_board_caps()`) OR the bits the image's build turns on.
  The keyboard, the mouse, the dongle and the joystick all report it in
  `GET_PERSONALITY_MAP`.
  - keyboard: also ENCODERS when the board has encoders, POINTER when it has a
    pointing sensor;
  - mouse: USB, USB_HID, BUTTONS, POINTER, plus RADIO_2G4 / BATTERY /
    FLASH_STORAGE as built;
  - dongle: USB, USB_HID, RADIO_2G4.
- New bits: **17 `ANALOG_AXES`** (sticks, triggers, throttle read from an ADC
  or a sensor) and **24 `HID_GAMEPAD`** (a gamepad or joystick HID interface;
  bits 24..31 were already reserved with "joystick HID" among them).
- Meaning: `hw_caps` says what hardware is present. What can be configured is
  still the manifest.
- Same step: the mouse wires the report-rate ops, so `GET_RATE_LIMITS` and
  `SET_REPORT_RATE` answer on it. USB ceiling = the pointer interface's IN
  polling period; radio ceiling = `CONFIG_REMAPPR_MOUSE_RADIO_RATE_CAP_HZ`
  (1 kHz: the dongle's own USB leg). With no rate set every report goes at
  once, as before; a lower rate paces the reports (`lib/report_rate`
  `remappr_report_rate_wait_us`) while the accumulator coalesces. The rate
  belongs to the unit, not the config: its own settings key, so a COMMIT
  does not reset it.
- As built: board caps are inferred from nodes that are the fact —
  `zephyr,hid-device` → USB_HID, `gpio-keys` → BUTTONS, `gpio-qdec` /
  `nordic,nrf-qdec` → ENCODERS, `remappr,mouse` → POINTER, `remappr,slider`
  → SLIDERS, `remappr,battery` → BATTERY, `remappr,haptic` → HAPTIC,
  `analog-axis` → ANALOG_AXES; `remappr,capabilities` declares the rest
  (`has-analog-axes`, `has-hid-gamepad` added).

## §2 INPUT namespace and `GET_INPUT_LAYOUT`

New namespace **INPUT = 0x09**: personality-neutral input verbs (the layout
now; later live input state and labels). `KEYBOARD.GET_KEY_LAYOUT` stays as it
is for existing hosts.

`INPUT.GET_INPUT_LAYOUT` = **0x01**, plaintext read, arg `u16 start` (absent =
0), paged exactly like `GET_KEY_LAYOUT`:

```
header (7 B): u8 version (=1) | u8 form | u16 total | u16 start | u8 count
entry (20 B): u8  class      remappr_input_class
              u8  shape      draw hint, 0 = the class default
              u16 input_id   stable within the device: (class << 8) | ordinal
              u16 position   binding position, 0xFFFF = none
              u16 x, y, w, h centi-units, top-left corner
              i16 rot        centi-degrees, clockwise
              u16 rotx, roty centi-units
```

7 + 2 × 20 = 47 bytes fit one bare 64-byte frame; about 15 entries fit one
request through §9.2 fragmentation.

- `form`: 0 from the personality, 1 keyboard, 2 macropad, 3 mouse, 4 gamepad,
  5 flightstick.
- `remappr_input_class` (a new wire enum, append-only): KEY 0, BUTTON 1,
  ENCODER 2, WHEEL 3, SENSOR 4, STICK 5, TRIGGER 6, HAT 7, AXIS 8, SLIDER 9.
  Not `remappr_ui_kind`: its SLIDER = 3 / TOUCH = 4 clash with the wire
  `remappr_input_kind` CONSUMER = 3 / SYSCTRL = 4.
- `shape`: 0 auto, 1 key, 2 round, 3 pill, 4 stick, 5 dpad, 6 hat, 7 trigger,
  8 trigger-side, 9 wheel, 10 ring, 11 knob, 12 sensor, 13 mouse-left,
  14 mouse-right.
- Source: a new devicetree binding `remappr,input-layout` (`form`, one child
  per input: `class`, `shape`, `rect = <x y w h>` in centi-units, optional
  `rot` and `pivot`, `input-code` or `position`, `label`), turned into a const
  table at build time. Keyboards keep `remappr,keymap` `placement` for their
  KEY entries (plus extra inputs and encoders), served ahead of any
  `remappr,input-layout` children, so no keyboard board changes.
- Code: `lib/input_layout/` (pager and encoder, with tests),
  `remappr_control_set_input_ops()`, INPUT in `uni_namespaces[]`,
  `is_namespace_served`, the manifest and both routes. Also add the missing
  `GET_KEYMAP_BOUNDS` manifest entry.
- As built: `lib/input_layout` (pager + a table source that puts the keymap
  positions first, then the declared inputs, ordinals counted per class),
  `subsys/remappr/input_layout` (the devicetree table,
  `CONFIG_REMAPPR_INPUT_LAYOUT_DT`, on by default for the keyboard and the
  mouse), constants in `<dt-bindings/remappr/input_layout.h>`. The node takes
  `position` directly; `input-code` is left out until something reads it
  (live input). `input_id` is 0xFFFF past the 256th input of a class (the app
  then uses the position). A keyboard rotation past 180° is sent negative. On
  the mouse, the wheel's `position` is the HID button its click reports (2).
  The nRF52840 DK mouse declares its buttons, wheel and sensor.

## §3 Mouse buttons to actions

- Bindings use `TBL_ACTION_BINDING` (17); position = the HID button index
  (0..7). The mouse image turns on the personality adapter. On a button edge, a
  binding for that position wins; otherwise `button_map` applies, so existing
  configs behave the same.
- New action kind **7 `DEVICE`** (the first of the 7..15 growth block, not tied
  to a personality): 1 DPI_CYCLE, 2 DPI_UP, 3 DPI_DOWN, 4 DPI_SET
  (arg0 = dpi), 5 SNIPER (while held, arg0 = dpi). `MOUSE_NODE` may emit it.
- DPI stages: `TBL_MOUSE` v3 tail `u8 stage_count (≤ 5) | u8 active |
  u16 stages[5]`. A compiler writes v3 only when stages are used.
- One action per button in this step. Hold actions need the shared behavior
  engine on the mouse (keymap-dsl gap #1); keyboard or media actions need a
  composite HID report on the mouse (gap #2). Both are later steps.
- As built: the personality adapter is bound to the behavior engine, which the
  mouse does not have, so the mouse resolves its bindings through
  `remappr_action_resolve()` directly (app/mouse main.c) and routes POINTER
  (button) and DEVICE; a binding it cannot emit falls back to `button_map`.
  The DPI state is `lib/mouse` `remappr_mouse_dpi_*`: a button's choice stands
  over the base DPI (the config's starting stage, or a live `SET_DPI`) until
  the base changes; a held sniper stands over both; nothing a button chooses is
  persisted. With stages listed the mouse starts on `stages[active]` (a
  compiler also writes it as `cpi`). The mouse refuses a binding past button 8
  or a DPI out of its range; `make_mouse_blob.py` writes both tables.

## §4 The joystick personality

- `REMAPPR_PERSONALITY_JOYSTICK_NODE = 5`, known to `remappr_personality_is_known`;
  role resolution requires BUTTONS or ANALOG_AXES. Radio device type
  JOYSTICK = 4.
- A new image, `app/joystick`, on the device-config path like `app/mouse`.
- Inputs through the Zephyr input subsystem: axes from Zephyr's
  `zephyr,input-analog-axis` driver (ADC, deadzone, invert, calibration and its
  settings), buttons from gpio-keys `zephyr,code`, a hat from the four d-pad
  codes.
- One fixed HID report, Gamepad (0x05) or Joystick (0x04) usage chosen by the
  devicetree `form`: `u32 buttons (32) | u8 hat (low nibble, 8 = centred) |
  i16 X, Y, Z, Rx, Ry, Rz` = 17 bytes, no report id; unused fields stay 0. USB
  first; over the radio and the dongle later.
- Action kinds: **16 GAMEPAD_BUTTON** (code = 1..32), **17 GAMEPAD_HAT**
  (code = direction 0..7), **18 GAMEPAD_AXIS** (code = axis 0..5, arg0 = i16
  value); 19..23 stay reserved. `JOYSTICK_NODE` may emit GAMEPAD_*, DEVICE and
  OUTPUT. Button bindings use `TBL_ACTION_BINDING` (default: button i →
  GAMEPAD_BUTTON i + 1).
- **`TBL_JOYSTICK` (id 28)**: `u8 hat_ways` then per axis 8 bytes `{u8 input,
  u8 out_axis (0..5, 0xFF off), u8 flags (bit0 invert), u8 curve (0 linear,
  1 aggressive, 2 relaxed, 3 precise), u8 inner_pct, u8 outer_pct, u16 rsvd}`.
  Calibration (raw min, centre, max) belongs to the unit, not the config: it
  lives in settings, never in the blob.
- JOYSTICK verbs (0x03), provisional while the manifest's `ns_version` is 0
  (instead of the undefined `proto_minor`):

| Op | Verb | Access | Arg → reply |
| --- | --- | --- | --- |
| 0x01 | GET_AXIS_STATE | plaintext | — → `u8 ver \| u8 n \| n × i16 \| u32 buttons \| u8 hat` |
| 0x02 | SET_AXIS_MAP | sealed, live until COMMIT | `u8 axis \| u8 out_axis \| u8 flags` |
| 0x03 | SET_DEADZONE | sealed, live until COMMIT | `u8 axis \| u8 inner_pct \| u8 outer_pct` |
| 0x04 | CALIBRATE | sealed | `u8 axis \| u8 step`: 0 begin, 1 centre, 2 finish and save, 3 cancel, 4 reset, 5 undo |
| 0x05 | GET_AXIS_CONFIG | plaintext | — → per axis `{out, flags, curve, inner, outer, i16 min, centre, max}`, then per axis `{u8 fuzz, u8 cal_flags}` |

- As built (2026-10-15):
  - Zephyr's compatible is `analog-axis` (not `zephyr,input-analog-axis`), and
    its calibration has no centre (it centres on (min + max) / 2) and an
    absolute raw deadzone. So the board sets the driver to pass raw counts
    through (`in = out = 0..4095`, no deadzone) and `lib/joystick` does the
    rest: calibration {min, centre, max} with each side scaled on its own
    span, inner/outer deadzone, curve (aggressive 1 - (1 - t)², relaxed t²,
    precise t³), invert. The calibration is the app's own settings key
    `remappr/joy/cal`, not the driver's `aa-cal`.
  - `TBL_JOYSTICK` v1 carries an explicit count: `u8 hat_ways (0 = 8) |
    u8 axis_count | count × 8 B`, so a later version can append. `input` is the
    analog input (analog-axis child order), each listed once; an input with no
    entry keeps the default (same axis, linear, no deadzone).
  - `GET_AXIS_STATE` sends `{i16 raw, i16 value}` per input (raw for the
    calibration screen); `GET_AXIS_CONFIG` starts `u8 version | u8 hat_ways |
    u8 n`. CALIBRATE's axis 0xFF means every input; finish needs a centre and
    64 counts each side, and takes all the selected inputs or none.
    CAP_JOYSTICK is bit 15.
  - A button's binding position is its place among the gpio-keys children.
    Default: a d-pad code (BTN_DPAD_*) holds its hat direction, any other
    button reports position + 1. Holds are counted, so two inputs on one
    button keep it down until both let go; opposite d-pad directions cancel; a
    4-way hat reports a diagonal as its vertical direction. A binding the
    joystick cannot emit falls back to the default. Bindings past position 40
    are refused. A COMMIT releases every hold.
  - Input layout: a STICK's position is its click; a HAT's is its up
    direction, with down, left and right next; the n-th STICK reads analog
    inputs 2n and 2n + 1.
  - USB PID 0x0004, "Remappr Joystick". The nRF52840 DK overlay: X / Y on
    Arduino A0 / A1, click D2, d-pad D3–D6, the DK buttons as A / B / X / Y.
    The wired pins (P1.03–P1.07) detect edges by SENSE (`sense-edge-mask`):
    gpio-keys takes a GPIOTE channel per pin and the nine keys outnumber the
    eight channels. The main stack is 4 KB: VALIDATE_CONFIG overflowed 1 KB.
  - Deadzone suggestion (2026-10-15, first hardware bring-up): a capture
    also notes holds — a reading that stays within 40 counts for 150 ms —
    and keeps the latest 16. Holds are timed, not counted: analog-axis
    reports only changes, so a still stick sends no samples (the main loop
    ticks the capture) and a slow sweep sends many small ones (which once
    passed for a hold and suggested inner 21 %). At finish, holds within
    12 % of a side from the centre are rests (inner = furthest + 1 %), holds
    past 90 % are ends (outer = 100 − weakest + 1 %); anything between is
    neither, so inner <= 13 % and outer <= 11 %. FINISH replies them
    (`u8 version | u8 n | n × {inner, outer}`, 0xFF = none). The app shows
    them per stick with Apply, which stages them like any edit.
  - Calibration review against dualshock-tools and calibrate-joystick
    (2026-10-15):
    - Centre from rests: CENTRE takes the still window the stick rests in
      (its midpoint, not one reading) as a first guess; FINISH takes the
      midpoint of every rest within 12 % of it. A stick let go from one side
      stops short on that side, so one reading carried that bias into the
      centre and doubled the inner deadzone needed. Inner = the furthest
      rest from that centre plus half its jitter, + 1 % (<= 14 %).
    - Noise filter: a hold is where the stick settled — the readings from
      the moment the window counts as still, not the creep back before it
      (first HW run: whole-window spreads hit the 40-count band, true rest
      noise is 16–17 counts p-p) — and keeps their spread, and their jitter:
      the spread over the first 150 ms of it (second run: an open-ended
      settled band still caught a long rest's spikes and drift, 26–29); FINISH
      stores the rests' median jitter as the input's `fuzz`, applied to raw counts before the calibration the way
      the Linux input core does (`remappr_joy_defuzz`: within fuzz/2 stay,
      within fuzz a quarter, within 2·fuzz half, else follow). The capture,
      the rim and GET_AXIS_STATE's raw see the unfiltered count. The stored
      record gained a version byte (1) and `fuzz`; a version-0 record (38 B)
      still loads, with no filter.
    - Radial sticks: `TBL_JOYSTICK` / SET_AXIS_MAP flags bit1 RADIAL. When
      both inputs of a stick (2n, 2n + 1) carry it, each takes its deadzones
      and curve on the stick's distance from centre (`remappr_joy_shape_stick`),
      then its own invert; the distance reads full from 32767, so a square
      gate's corner reports a full circle. A stick input the config leaves
      out (the board's STICK entries) is radial by default; an entry decides
      for itself. While both inputs of a stick capture, their readings trace
      the rim in 16 directions (the furthest reading in each); a radial
      stick's FINISH suggestion takes inner from both axes' rests as one
      distance and outer = 100 − the weakest direction pushed past 80 % + 1 %.
    - UNDO (step 5): FINISH, RESET and UNDO keep the calibration they
      replace; UNDO swaps it back (a second UNDO goes forward again), for
      every selected input or none, until the unit restarts.
      GET_AXIS_CONFIG's tail `cal_flags` bit0 says one is kept.
    - Host side, calibrate-joystick's lesson: Linux gives a USB gamepad's
      axes `flat` = range/16 (12.5 % of a half-range) and `fuzz` = range/256;
      apps that honour `flat` stack it on the joystick's own deadzone. The
      app ships a hwdb rule that sets `flat` to 0 for 1209:0004.
  - Radio device type JOYSTICK = 4 pairs with the dongle and sends its
    report over the radio: §7.

## §5 Steps

Each step: all twister suites green on `native_sim`, the touched apps build,
the app mirrors the wire change.

1. §1 — `hw_caps` on every image, the two new bits, the mouse report rate.
2. §2 — INPUT namespace, `GET_INPUT_LAYOUT`, `remappr,input-layout`, keyboard
   and mouse wiring, the manifest fix.
3. §3 — action kind `DEVICE`, mouse action bindings, `TBL_MOUSE` v3.
4. §4 — the joystick personality, image, report, action kinds, `TBL_JOYSTICK`
   and verbs. Needs bring-up hardware.
5. §7 — the gamepad over the radio. Later — composite keyboard and consumer
   reports on the mouse and joystick, live input events, `GET_INPUT_LABEL`,
   `TBL_LAYOUT` (geometry drawn in the app's builder), hold actions.

## §6 Found while mapping

- `GET_KEYMAP_BOUNDS` is served but missing from the manifest (fixed in §2).
- `ui_input.h` SLIDER = 3 / TOUCH = 4 clash with the wire `remappr_input_kind`
  CONSUMER = 3 / SYSCTRL = 4 (the wire now also has SLIDER = 5, 2026-11-13).
- RUCP §5.9 says the next DONGLE opcode is 0x0A; that is `ENTER_BOOTLOADER`.
  The next free one is 0x0B.
- Table 27 is promised to `TBL_UPDATE` but is not in `config_blob.h`.
- "Phase G/H" names GAMEPAD/AUDIO in `action.h` and keymap-dsl but safe mode
  and diagnostics in `docs/standards`.
- `hub_relay.c` wrote a pipe's radio `device_type` where LIST_NODES and
  GET_NODE_INFO say "personality". They agree for keyboard (1) and mouse (2);
  a radio joystick (device type 4) would have read as personality 4, DONGLE.
  Fixed in §7: the record maps it through
  `remappr_personality_from_device_type()`.

## §7 The joystick over the radio

Approved 2026-10-15. A joystick pairs with the dongle like a mouse and its
gamepad report reaches the host through a gamepad interface on the dongle.

- **Wire** (append-only).
  - Uplink report `REMAPPR_RADIO_REPORT_GAMEPAD = 0x0B`, a fixed 17-byte
    payload: the USB gamepad report verbatim (`u32 buttons | u8 hat |
    6 x i16 axes`, `remappr_joy_report_encode()`), input-class 4-byte MIC.
    2 + 17 + 4 = 23 bytes on the air. `REMAPPR_RADIO_GAMEPAD_NEUTRAL` is the
    neutral payload (no buttons, hat 8, axes 0).
  - Pairing accepts `JOYSTICK = 4` on both ends (KEYBOARD, MOUSE, CONFIG_TOOL
    and JOYSTICK; NONE and anything newer are refused).
  - DONGLE LIST_NODES, GET_NODE_INFO and GET_MASTER carry the node's
    personality, as RUCP §5.9 says: the dongle maps the device type (joystick
    5; a config tool 0, not 3). GET_PIPE_TABLE keeps the raw device type.
    The mapping is header-inline in `role.h`, so the dongle needs no role
    manager.
- **Delivery.** A gamepad report is full state, so nothing is kept sealed:
  the link holds the newest state and, until a HW ACK proves the dongle has
  it, seals and sends it again in every owner slot. A newer state replaces it
  in flight. It is never given up while linked, so a stick let go cannot stay
  deflected. After a link loss a state off neutral is sent again once linked.
  A joystick takes the dense (mouse-class) TDMA slots.
- **Node.** `REMAPPR_RADIO_DEVICE_JOYSTICK` in the device-type choice
  (`app/joystick` defaults to it). `remappr_hid_sink` gains a `gamepad` op and
  `remappr_host_link_gamepad()` routes the report over the one active link:
  USB while it is configured, else the dongle. A switch sends the neutral
  report to the link left behind. The control plane also serves frames the
  dongle relays (`joystick_control.c`, as on the mouse), so the app's joystick
  node view and `control_cli joy-* --short-id` work through the dongle.
  Radio build: `-DEXTRA_CONF_FILE=radio_local.conf` (preset
  `joystick-52840-radio`). The SPI coprocessor tier has no gamepad yet
  (`remappr_radio_input_gamepad()` returns `-ENOTSUP`).
- **Dongle.** A sixth input interface, `hid_gamepad` (17 bytes, Gamepad
  usage, after `hid_ctrl` so the existing interface numbers stay), is built in
  so a joystick works with no rebuild, but is on the bus only while a joystick
  node is online: the dongle boots without it, re-enumerates with it when one
  comes online, and without it `REMAPPR_DONGLE_GAMEPAD_DETACH_MS` (5 s) after
  the last goes offline. Disabling the node drops it
  (`REMAPPR_DONGLE_HID_GAMEPAD` follows the devicetree). It takes the last
  free IN endpoint on the nRF52840. One gamepad at a time: the pipe that last
  moved it off neutral owns it, and the failsafe, an unbond or the owner's
  link loss put it back to neutral. Two joysticks at once, and a flight stick
  enumerating as a Joystick through the dongle, are later.
- **Hardware** (2026-10-15, DK joystick + nRF52840 Dongle). The DK re-paired
  as JOYSTICK on its old pipe (device_id reuse); LIST_NODES reads personality
  joystick; `joy-config` / `joy-state --short-id 2` answer through the relay.
  With the joystick's USB pulled, 1350–2300 reports in 12 s reach the dongle's
  gamepad (~190/s): full deflection in 32 of 32 directions, radial circle;
  DK buttons 1–4 arrive with clean press and release edges. Found on the way:
  an nRF52840 that sees VBUS go kept its HID interfaces "ready", so a joystick
  pulled from USB kept submitting there; the shared usbd latch now counts
  VBUS_REMOVED as no host (`subsys/remappr/hid/usbd.c`).
- **Tests.** `radio_proto` (golden 0x0B packet, neutral payload, fixed size,
  MIC), `radio_crypto` (joystick pairs, type 5 refused on both ends),
  `radio_link` (sent once when ACKed, lost frame resends the newest, lost ACK,
  never gives up, resent after relink, quiet until the first input),
  `dongle_hub` (routing, failsafe and unbond neutral, LIST_NODES personality),
  `host_link` (follows the active link, neutral on switch, gamepad-only sink).
