# Design: Haptic + Slider parts (P6 rest) — PROPOSAL 2026-11-12, needs OK

Parent: [part-interface-design.md](part-interface-design.md) (P6 output parts). After this every class in the registry
(POINTER..BATTERY) has a part. Wire spec to extend: fw `docs/protocols/part-wire-v1.md`.

## 0. Today (fw 42e1e23)

- **Haptic** `subsys/remappr/ui/haptic/haptic.c`: module, ONE actuator (`DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_haptic)`,
  PWM duty = amplitude). Fired by LIGHTING.HAPTIC_PULSE (host) / cluster_node -> node-bus HAPTIC_TRIGGER flood ->
  every node renders the pure envelope (lib haptic.h: CLICK / DOUBLE_CLICK / BUZZ / RAMP). Not a part: no settings,
  nothing in GET_PARTS, the app cannot see or test it.
- **Slider** `subsys/remappr/ui/slider/slider_svc.c`: SYS_INIT, one entry per `remappr,slider` node; meaning is
  HARDCODED in DT (`function = "rgb-brightness"`, the only enum value) + `deadband` / `poll-ms` DT props.
  Not a part. Keyboard main loop calls `remappr_slider_poll()`.
- Client already models slider meaning: `CanonLayer.sliderBindings[pos] = {map, min, max, steps, up, down}`
  (maps volume / brightness / backlight / rgb_brightness / rgb_hue / mouse_wheel / keys / custom) — used by the
  other-firmware compilers only; the Remappr compiler drops it.

## 1. Split

| layer | owns | where |
|---|---|---|
| Haptic part (one per `remappr,haptic` node) | actuator, strength, test | `drivers/haptic/remappr_pwm_haptic_adapter.c` (PWM). Later a DRV2605 = Zephyr haptics driver + its own adapter |
| Haptic service | envelope render, HAPTIC_TRIGGER sink, fan-out to every haptic part | haptic.c (kept, loops parts) |
| Slider part (one per `remappr,slider` node) | ADC, read period, deadband, invert, end calibration, 0..255 position | `drivers/adc/remappr_slider_adapter.c` (from slider_svc.c) |
| Slider meaning | what a position does, per layer | keyboard personality + **TBL_SLIDER** (WIRE, §4) |

## 2. Haptic part (no wire change: registry ids only)

- Class 10 HAPTIC, name "Haptic", channels 1, GET_IO `{0x83 PULSE, count 1, a = 0 (PWM; reserved: LRA/ERM kind)}`.
- Settings (new ids 0x80-0x8F "haptic", append-only):
  | id | name | type | note |
  |---|---|---|---|
  | 0x80 | STRENGTH | INT % 0..100, default 100 | scales every effect's intensity; 0 = off |
  | 0x81 | MIN_DUTY | INT % 0..50, default 0, ADVANCED | duty below which an ERM stalls: amplitude maps onto MIN..100 |
- Procedure 0x03 TEST (one step, 0 phases): plays one CLICK at the current strength on this part only. The app's
  generic procedure button = "Test" with no new verb.
- Service: `remappr_haptic_fire` unchanged (flood); the sink renders on EVERY haptic part with its own strength.
  Binding `remappr,haptic.yaml` includes `remappr,part.yaml` (setting-defaults), keeps `pwms`.
- Not in scope: personality-side triggers (buzz on layer change / key press / caps). That is meaning -> a config
  table later; today only the host verb + cluster events fire it.

## 3. Slider part (no wire change: registry ids only)

- Class 12 SLIDER, name "Slider", channels 1, GET_IO `{0x02 ABS, count 1, a = 8}` (position 0..255).
- Settings (reuse shared ids where meaning matches; one new):
  | id | name | type | note |
  |---|---|---|---|
  | 0x30 | SCAN_PERIOD_MS (reused) | INT ms 5..500, default 50, ADVANCED | was DT `poll-ms` |
  | 0x40 | AXIS_INVERT (reused) | BOOL, default 0 | top = 0 |
  | 0x45 | DEADBAND (NEW) | INT steps 1..32 of 0..255, default 4, ADVANCED | was DT `deadband` |
- Procedure AXIS_CALIBRATION 0x02 reused: phase 1 slide end to end (NEXT ends it), result = raw min/max, stored
  like the joystick's (`remappr/part/<cls>-<model>-<n>/0/2`), UNDO works. Metrics RAW 0x10, CAL_MIN 0x11,
  CAL_MAX 0x13. A worn pot that never reaches the rails then still gives full 0..255.
- Ingress: the adapter emits an input event (INPUT_ABS_MISC, value 0..255) through its own input device, like
  every other part input; the keyboard maps (device -> part idx -> layout position with element slider).
- DT `function` / `deadband` / `poll-ms`: deprecated, still read for one release (function = fallback meaning
  when the config has no TBL_SLIDER; deadband / poll-ms = setting defaults).

## 4. TBL_SLIDER (config table id 32, version 1) — WIRE, needs OK

What a slider does = keyboard config, per layer, like TBL_ENCODER. Little-endian:
```
u16 count
per entry (12 bytes):
  u8  part        slider part index (GET_PARTS order)
  u8  layer       0xFF = every layer without its own entry
  u8  map         0 none, 1 rgb_brightness, 2 rgb_hue, 3 backlight, 4 volume, 5 screen_brightness,
                  6 mouse_wheel, 7 keys
  u8  flags       rsvd 0
  u8  min, u8 max output range on 0..255 (levels); default 0 / 255
  u8  steps       steps across the travel (volume / brightness / wheel / keys), 1..100; 0 = map default
  u8  rsvd
  u16 up_bh, u16 down_bh   map keys: BEHAVIOR indices (0xFFFF none), like TBL_ENCODER cw/ccw
```
- Device-own levels (rgb_*, backlight) set the value directly; computer levels (volume, screen_brightness) and
  wheel send consumer/HID steps as the position crosses step boundaries (the computer never reports back).
- `custom` from the client config compiles to `keys` (up = action, down none) with a warning; motor fields are
  not wired (no motor fader part yet).
- Consumer registry (REMAPPR_CONFIG_CONSUMER_DEFINE) -> no edit in the store gate. VALIDATE: part is a SLIDER,
  map known, min <= max, behavior indices in range.

## 5. Client / app

- Client: sensorRegistry names (HAPTIC/SLIDER settings, TEST proc), `compilers/remappr/slider.ts` (encode/decode
  TBL_SLIDER from `sliderBindings` by layout position -> slider part via the layout entry's part idx), decode back.
  Haptic: nothing new beyond names (part shows in the generic part settings with its Test button).
- Slider meaning editor exists only in the BUILDER (BindingPicker `sliderBindings`); the app editor has none.
  App: reuse the builder's slider binding picker for a key with `element: "slider"` (generalize, no copy), gated on
  the device listing a SLIDER part; part settings render generically.

## 6. Phases (each green: twister + client + app gates)

| D | what | wire | HW |
|---|---|---|---|
| H1 | haptic part adapter + service fan-out + STRENGTH/MIN_DUTY + TEST, native_sim tests | ids | rig: PWM on a free pin -> LED or scope (no actuator here) |
| S1 | slider part adapter (from slider_svc), settings, calibration, input event; DT fallback meaning | ids | rig fader A5 |
| S2 | TBL_SLIDER decode + keyboard apply (maps 1-7) | **yes** | rig fader: rgb brightness + volume steps |
| S3 | client compiler + names + app gating | no | rig via client harness, then app |

## 4b. TBL_SLIDER REVISED (2026-11-13, replaces §4; APPROVED by user 2026-11-13)
Firmware knows two kinds only; the client compiles every map into one of them (no per-function list in firmware):
```
TBL_SLIDER id 32 v1: u16 count, per entry 10 bytes:
  u8  slider    rank among SLIDER parts (like TBL_ENCODER's encoder index; immune to part-index shifts)
  u8  layer     0xFF = any layer without its own entry (exact active layer wins, as encoders)
  u8  kind      1 LEVEL (the device's own value), 2 STEPS (fire behaviors as the position crosses steps)
  u8  arg       LEVEL: target 1 rgb_brightness, 2 rgb_hue; STEPS: steps across the travel 1..100
  u8  min, max  LEVEL: output range on 0..255 (min > max = reversed); STEPS: rsvd 0
  u16 up_bh     STEPS: BEHAVIOR index fired per step up   (0xFFFF none)
  u16 down_bh   STEPS: BEHAVIOR index fired per step down (0xFFFF none)
```
- Client: volume -> STEPS(vol up / vol down), screen brightness -> STEPS(bri up / bri down), mouse_wheel -> STEPS(wheel
  up / down), keys -> STEPS(up, down), custom -> STEPS(action, none); rgb_brightness / rgb_hue -> LEVEL; backlight ->
  not in Remappr firmware (compiler warns, left out).
- Firmware: VALIDATE refuses unknown kind / target, slider >= SLIDER count, behavior index out of range. Engine
  remappr_engine_slider(e, slider, pos): STEPS fires |step(pos) - step(last)| taps of up/down via the encoder tap
  path; LEVEL sets RGB val / hue on the run-loop thread. A slider with a TBL_SLIDER entry loses its DT fallback.

## 7. Open questions

1. TBL_SLIDER layout + id 32 as above? (or fold slider maps into TBL_ENCODER v2 as a "slider" entry kind)
2. Haptic settings STRENGTH + MIN_DUTY + TEST procedure — enough, or also an "effect for the Test button" choice?
3. Order: H1 first (small, no wire), then S1-S3? Rig has no actuator: OK to verify haptic with an LED on a PWM pin?

## 8. Decisions (user, 2026-11-12/13)
- Haptic PARKED: no device has an actuator; the rig cannot test it. Revisit when a motor / DRV2605 exists.
- Slider first. The rig fader (June, fw b7372f8: wiper A5/PC0, ends 3V3/GND) is NOT connected now -> build +
  native_sim (ADC emulator); HW check once the user re-wires it.

## Progress
- 2026-11-13 S1 DONE + pushed (fw 079d6ba feat/all-devices, client d3196ae design/review-fixes; twister 1732/1732, client 1582): drivers/input/remappr_slider.c (Zephyr input device per
  remappr,slider: work-item read every period, lib/ui/input scale + gate, INPUT_ABS_THROTTLE 0..255, sweep capture,
  pause/resume) + remappr_slider_adapter.c (SLIDER part: 0x30 Read period, 0x40 Invert, NEW 0x45 DEADBAND, proc 0x02
  one phase, result u16 lo|hi, metrics RAW/CAL_MIN/CAL_MAX, power SLEEP+ pauses) + drivers/input/include/remappr/slider_input.h;
  lib/ui/input gate/scale/capture; slider_svc = DT `function` fallback via INPUT_CALLBACK latch + run-loop poll
  (function now optional; deadband/poll-ms = setting defaults); binding includes remappr,part-settings.yaml.
  tests/part_slider 7/7 + ui_input 3 new. Rig image builds, slider_part_0 registered.
- Found: TBL_PART addresses parts by INDEX (link order by entry name), so a firmware update that adds a part
  sorting before others shifts their index and a stored config with entries for them may fail the store gate.
  Rig config has no TBL_PART -> unaffected. General issue, not fixed (same class as the part-result key fix 6de1ce5).
- 2026-11-13 S2 DONE + pushed (fw 9e7590f feat/all-devices; twister 1746/1746; rig image builds, not flashed): REMAPPR_TBL_SLIDER = 32 + wire doc in config_blob.h + part-wire-v1.md;
  lib/config_blob/decode_sliders.c (kmd_decode_sliders into pools->sliders / keymap.sliders, kind Dispatch Map
  LEVEL/STEPS, reserved fields must be 0 / 0xFFFF, behaviors via kmd_resolve_output shared with encoders;
  remappr_config_sliders_check(blob, len, slider_count)); caps gate TBL_SLIDER non-empty -> CAP_SLIDERS;
  engine remappr_engine_slider(e, {slider, from, to}, &level) -> UNBOUND / DONE / LEVEL (exact layer wins,
  STEPS step(p) = (p*n+127)/255 taps via eng_encoder_fire, LEVEL min..max mapped, reversed if min > max);
  slider_svc: latches every slider, rank = remappr_part_class_rank(dev, SLIDER), poll(bind) hands
  {rank, last, new} to the image hook, UNBOUND -> DT `function` fallback (now a LEVEL target via the same
  level_fns map: brightness + NEW hue), consumer check = slider < SLIDER part count; keyboard kb_slider_bind
  pumps the engine first (like encoders), cfg_sliders[8]. Tests: config_blob blob_slider 6, behavior slider 5,
  part_slider 8+9, capabilities +1. Not done: mode-A follower forwarding of slider moves (followers apply
  locally only); resource_budget does not count sliders.
- 2026-11-13 S3 DONE + pushed (user chose SLOTS like knobs): client 81d0750 / builder d0b373f / app 34c0345 (all
  design/review-fixes). keyboard.sliders[i] {x,y,key?} + layers[].sliders[i] (null = as on base layer); legacy
  per-key sliderBindings read once on load (syncSliders); config/slots.ts shared with knobs; syncInputSlots /
  remapInputKeys for geometry edits. compilers/remappr/slider.ts: rgb_* -> LEVEL (min..max % -> 0..255), volume /
  brightness / mouse_wheel / keys / custom -> STEPS (default 50 steps, clamp 1..100), base layer = 0xFF any,
  backlight warned + dropped; readSliders decodes back. Live: input-layout SLIDER entries -> PhysicalLayout.sliders
  slots (no longer drawn parts; slot order = layout order = firmware SLIDER rank, assumed); RemapprKeyboardService
  SliderApi by slot (+ maps = REMAPPR_SLIDER_MAPS), sliderFiller keeps runtime array; mock same model. App: stage
  draws free sliders after the keys (position keys.length + j), BindingEditor sliderSlotAt -> SliderEditor(slot),
  non-base empty = "Same as the base layer", map list filtered by SliderApi.maps. Gates: client 1596, app 2462 +
  typecheck, builder tests 190 (via app). Caught + fixed: slider behaviors must be added before the BEHAVIOR table
  is written. NOT done: browser check of the app slider editor on the rig layout; HW verify (fader not wired);
  device-card / preview thumbnails no longer draw the fader (it left `parts`).
- 2026-11-13 browser check on rig (edev + CDP): fader draws as a slider cap; clicking it now opens the editor (app
  664363d: positions past the keys open the picker); backlight hidden by SliderApi.maps; Volume shows 0-100 on the
  cap; keys mode Down D / Up E compiled to TBL_SLIDER 010000ff0232000005000800 (valid behavior idx, decodes back);
  layer 1 follows base ("Same as the base layer", cap E/D). Nothing committed to the device (discarded).
  Found (pre-existing, not slider): Discard clears the service but the editor keeps showing the edits (a key edit too).
- 2026-11-13 later: app 6b587c7 (design/review-fixes, pushed): start-page device card + layout-picker thumbnails draw
  free sliders again (freeSliderBoxes in features/sliders/model.ts; PreviewSlider in devicePreviewStore; blank
  SliderCap). fw ed311d0 (twister 1747/1747): resource_budget counts sliders (item "sliders", num_sliders vs sliders_cap; no diag wire change —
  encoders are not on the diag wire either). HW script ready (local bench tool, slidercheck.mts) (A DT
  fallback, B STEPS keys, C STEPS volume, D LEVEL brightness + reversed, E hue, F per layer; evdev tap counts with
  EVIOCGRAB; restores backup slidercheck-backup.rmbc; `tsx slidercheck.mts restore`). NOT run: fader not wired.
  Mode-A follower slider forwarding = WIRE change (new node-bus input kind + cluster slider offset in TBL_CLUSTER)
  -> needs a proposal first; not done.
- 2026-11-13 HW (rig, $WS/build_slider flashed): fader was MIS-WIRED (dual-gang B10K: ends 1 and 3 are at OPPOSITE
  ends of the body, wiper 2 in the 4-pin cluster; got hot) -> re-wired 1 GND / 3 3V3 / 2 A5. Sweep 0..4094.
  PASS: SLIDER part listed, slot editable, A DT fallback (no entry -> rgb brightness, no taps), STEPS keys B1-B3 and
  volume C1-C2 (net taps == steps moved exactly; nothing while still), the stored brightness entry (50 steps: 100 down /
  50 up for a 1.5 round trip), E hue LEVEL, restore byte-exact. OPEN: D LEVEL rgb_brightness (D1 passed once, failed
  once; D2 reversed failed twice) — waiting on what the strip did. F per layer skipped (rig config has 1 layer).
  Script checks net taps (stepOf first/last RAW); ONLY=BCD env runs a subset.
- 2026-11-13 HW D fixed: LEVEL ends stuck a few counts short (strip "very dim" at off) = deadband (default 4) swallowed
  the last slow step into an end. fw 7a3e3b1 (pushed): remappr_ui_slider_gate publishes an end (0/255) once reached;
  noise beside an end stays gated. Twister 1748/1748. Rig reflashed ($WS/build_slider rebuilt), ONLY=DE 7/7 PASS
  (D1 full off/full on on a slow slide, D2 reversed, E hue). HW slider status: everything PASS except F (rig has 1 layer).
  User idea (open): slider calibration that also sets the deadband — proposal: phase 2 "hold still" measures jitter,
  suggests DEADBAND through the existing part suggest op (like the joystick's fuzz); no wire change expected.
- 2026-11-13 slider calibration rest phase (user: "calibration for the deadband"; user chose noise floor IN the
  calibration result over suggestion+config): fw 4920ef8 (phase 2 let go -> jitter in 0..255 steps +1 = noise floor;
  gate = max(deadband setting, floor); result u16 lo|hi|u8 floor, 4-byte loads floorless; FUZZ metric; RESET drops,
  UNDO carries; twister 1750/1750), client e88c55d (generic phase-2 prompt), app b0ee66f (SliderCalibration under
  the slider editor via shared PartPanel; sliderPartOf = rank). HW 13/13 (relay-tools/slidercal.mts): floor 3 / 2,
  survives reset, forget clears. App calibration UI NOT browser-checked. Rig keeps a calibration (floor 2).
  User-seen "slider shorter": stored config maps slider to computer SCREEN brightness STEPS 50 while KDE moves 5%
  per press (20 steps) -> saturates halfway; not a fw bug. Steps choices lack 20 (8/16/32/50/100).
- 2026-11-13 user: slider STEPS default = 100 (one per percent). SLIDER_STEPS_DEFAULT/MAX moved to client
  config/sliders.ts + exported; compiler default 100 (client 5af1a62, test 00ff0264), builder 2700c7a, app 6b68f39
  (new level/keys bindings start at 100). Stored rig config still says 50 explicitly (not touched).
- 2026-11-13 app bd5cab9: Steps = 1..100 number field + picks 16/20/50/100 + computer-level hint; ProcedureRunner list numbering fix; browser-verified via edev CDP (calibration section + Steps field render; start-page card draws the fader).
