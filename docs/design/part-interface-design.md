# Design: one Part interface for every hardware addon (2026-10-22, no code yet)

Goal: every addon (sensor, matrix, buttons, encoder, wheel, analog axes, LEDs, haptic, display, slider,
battery) plugs in the same way. Adding a new part = driver + adapter + binding yaml. Nothing else changes in
firmware, client, app or builder.

Basis: the sensor subsystem already IS this model (map 2026-10-22, firmware 4a0b021). Generalize it; do not
invent a second one. Matches docs/plans/universal_modular_firmware_architecture_plan.md §7/§12 (modules, shared
UI+sensor subsystems, personality bindings).

## 1. Today

| kind | interface | self-description | config | per-unit results |
|---|---|---|---|---|
| sensor (PAW3395) | `remappr_sensor_api` + iterable registry | SENSOR ns, full descriptor | TBL_SENSOR by (idx,id) + dt `remappr,setting-defaults` | `remappr/sensor/<i>/<proc>` |
| joystick axes | none; app tables from analog-axis children | JOYSTICK ns, fixed structs | TBL_JOYSTICK fixed fields | `remappr/joy/cal` own state machine |
| matrix | Zephyr input + `kbd_matrix.h` direct calls, ONE matrix | KEYBOARD layout only | TBL_LAYER header tail | — |
| encoder / wheel | Zephyr qdec; REL code → index hardcoded | INPUT layout entry | TBL_ENCODER / TBL_MOUSE v2 | — |
| RGB | `remappr_rgb_backend` (one, Kconfig) | none | TBL_RGB | — |
| status LED, haptic, OLED, slider, battery | direct service calls, chosen nodes | none / LIGHTING fn | none | — |

Hardcoding to remove: kb_config.c:38-62 (one matrix), kb_input.c:47-61 (encoder index), mouse main.c:339-362
(button/REL maps), mouse_config.c:43-54 (CPI range dup of sensor), joystick_inputs.c:24-65 (axis order, dpad),
caps_dt.c (compatible→cap list), role_mgr.c:59-110, control.c ns list/versions, UI services started by hand.

## 2. The Part contract

**Part** = one hardware instance. **Personality** = what it means (bindings, HID). Part owns hardware and its
own settings; personality only consumes parts by class + capability, never by part name.

### 2.1 Descriptor (data, constant, per adapter)
```c
struct remappr_part_desc {
    const char *name;            /* "PAW3395" */
    uint8_t cls;                 /* registry class: POINTER, TOUCH, IMU, AXES, MATRIX, BUTTONS,
                                    ENCODER, LED_STRIP, LED, HAPTIC, DISPLAY, SLIDER, BATTERY */
    uint16_t model_id;
    uint8_t channels;            /* NEW: 6 axes, 3 encoders, N LEDs; 1 for a single unit */
    const struct remappr_part_input  *inputs;   /* NEW: what it emits (button/abs/rel, count) */
    const struct remappr_part_output *outputs;  /* NEW: what it accepts (pixels, pulse, frame) */
    const struct remappr_part_setting *settings; /* = today's remappr_sensor_setting */
    const struct remappr_part_procedure *procedures;
    const struct remappr_part_metric *metrics;
};
```
Setting gains flag `PER_CHANNEL` (deadzone per axis, invert per encoder). Everything else as sensor today:
id, BOOL/INT/ENUM, unit, min/max/step, options, ADVANCED / NEEDS_PROCEDURE / PERSONALITY.

### 2.2 Adapter ops (same as remappr_sensor_api, channel added)
```c
struct remappr_part_api {
    bool (*ready)(dev);
    int  (*get)(dev, ch, id, int32_t *v);
    int  (*set)(dev, ch, id, int32_t v, int32_t *applied);
    /* optional */ run, status, metrics, result_export, result_import, has_result;
    /* optional, output parts */ int (*render)(dev, ch, const void *frame, size_t len);
};
REMAPPR_PART_DEFINE(...)   /* iterable section, one per DT instance; any count */
```
Driver stays a plain Zephyr device (input device / led_strip / display). Adapter = thin dispatch map id→driver
call, like `remappr_paw3395_sensor.c`.

### 2.3 Generic subsystem (today's subsys/remappr/sensor, renamed + widened)
- settle + value layering: hardware → dt `remappr,setting-defaults` → TBL entry → live SET (cleared at COMMIT).
- validate at VALIDATE_CONFIG: part exists, setting listed, channel < channels, range, not PERSONALITY.
- procedure results stored per unit `remappr/part/<idx>/<ch>/<proc>`. Joystick calibration becomes a
  procedure of the AXES part (phases CENTRE / sweep / finish; UNDO = restore previous result).
- **Input ingress**: one INPUT_CALLBACK maps (device, event code) → (part idx, input #) from the descriptor.
  Personalities receive part inputs, not raw REL_WHEEL / BTN codes. INPUT layout entries reference part idx.
- **Capabilities** inferred from registered part classes (replaces caps_dt compatible list).
- **Module start**: every part's subsystem is a `REMAPPR_MODULE_DEFINE`; no hand-started UI services.

### 2.4 Registry (include/dt-bindings/remappr/*.h, append-only, wire-frozen once shipped)
- classes extended (above). Setting ids global, one numbering, shared names across parts
  (`debounceMs`, `pollMs`, `invert`, `deadzoneInner`, `brightness` reusable by any part that has them).
- client registry GENERATED from the header (names/labels), never hand-mirrored.

### 2.5 Devicetree
- `remappr,part.yaml` (today `remappr,sensor-settings.yaml`): `remappr,setting-defaults = <ch id value ...>`.
- part bindings keep ONLY wiring props (pins, bus, reg). Setting-like props (PAW3395 res-cpi, angle-snap,
  invert-x...) deprecated → setting-defaults. `remappr,mouse` cpi-min/max removed (range = descriptor).

### 2.6 Wire (PROPOSAL — needs OK)
- SENSOR ns 0x0A becomes PART (same id, same verbs 01-07), freeze ns_version 0 → 1.
  GET_SENSORS → GET_PARTS reply gains `channels`, inputs, outputs; GET/SET_SETTING gain a channel byte.
- TBL_SENSOR (29) → TBL_PART: entry `{u8 part, u8 id, u8 ch, u8 rsvd, i32 value}` (ch takes a reserved byte;
  ch 0 = today's meaning, so existing blobs stay valid).
- JOYSTICK ns + TBL_JOYSTICK shaping fields, TBL_MOUSE cpi-ish, TBL_LAYER matrix tail: become part settings;
  personality tables keep only meaning (bindings, HID mapping, DPI stages, accel). Old tables read for one
  release, then dropped.

### 2.7 Build-time manifest
- fw tool reads every binding that includes `remappr,part.yaml` → `parts.json`
  {compatible, cls, bus (spi/i2c/gpio/adc from include), wiring props: name, type, required, description}.
- client board generator emits any part generically from it; builder board form renders from it.

## 3. Client / app / builder

- `SensorApi` → `PartsApi` facade; app settings UI (SensorSettings / ControlInspector) already descriptor-driven,
  widened to channels. Joystick deadzone/curve/calibration UI renders from the AXES part descriptor.
- builder: saved descriptor per part in the board config (`node.parts[i].descriptor`), `node.parts[i].defaults`;
  Reset (last saved) / Hard reset (firmware defaults); section hidden without a saved copy.
- config compiler: TBL_PART by registry name, checked against saved/live descriptors.

## 4. Phases (each ends green: twister + client 1352 + app gates)

| P | what | wire? |
|---|---|---|
| 1 | rename sensor subsys → part subsys in place; sensor = class POINTER. Pure refactor | no |
| 2 | channels + PER_CHANNEL; matrix adapter (debounce/poll), encoder adapter, remove kb_config/kb_input hardcodes | internal only |
| 3 | AXES adapter for analog-axis; joystick calibration → part procedure; joystick app consumes parts | yes (P5) |
| 4 | generic input ingress + caps from registry + modules start everything | no |
| 5 | wire freeze: PART ns v1 + TBL_PART + legacy-table migration | **yes — propose with byte layouts** |
| 6 | output parts: LED strip, status LED, haptic, display, slider, battery adapters | rides P5 |
| 7 | parts.json generator, generated client registry, PartsApi, app + builder generic UI | no (data) |

HW re-verify after P3 (joystick cal through dongle) and P5 (mouse 12/12, joystick 9/9, keyboard).

## 5. Open questions
1. OK to fold JOYSTICK shaping + matrix timing + mouse CPI range into part settings (personality tables keep
   only meaning)?
2. Wire freeze (P5): keep ns id 0x0A renamed PART, or new id 0x0B and leave SENSOR as is?
3. Order: start P1 now (pure refactor, no wire), or write the P5 byte-level proposal first?

## Progress
- 2026-10-22 P1 DONE: fw c5917b6 (+9988599 untrack bench) on feat/all-devices, pushed. Rename only; SENSOR ns,
  TBL_SENSOR, dt-bindings ids, storage key remappr/sensor/... unchanged. Twister 1589/1589; mouse/kb/joy images
  build; DK HW: relayed `sensors` (13 settings), lift cal result kept, metrics live.
- Gap found: twister never builds the PAW3395 adapter (codemod missed CONFIG_REMAPPR_PAW3395_SENSOR in
  drivers/input/CMakeLists.txt -> empty registry, gate stayed green). Add a build-only twister scenario
  (app/mouse nrf52840dk + sensor overlay, assert registry non-empty) in P2.
- Questions §5 1/2/4 still unanswered (user said "continue"); P2 internal-only, P3+ wire needs OK.
- 2026-10-22 P2 (matrix half) DONE: fw cd219a5 (find_next, reset, inline settle, part_* internals), 14aa34c
  (paw3395_driver .part scenario = adapter-build gap closed), ee5c915 (MATRIX class 5 + 0x30-0x32, kbd matrix
  adapter, kb_config drives every matrix via parts, BUILD_ASSERT store+matrix needs PART, tests/part_matrix);
  client eb8d3df (registry names + SensorClass matrix). Twister 1613/1613; client 1355; app typecheck ok.
  Images: kb (dk, radio, promicro) + proto_matrix shield (kbd_matrix_part_0 registered) + mouse. DK mouse HW ok.
  bench14 shield on nucleo_u575zi_q fails kb_layout.c keymap-count BUILD_ASSERT: pre-existing, untouched.
- Design change vs plan: no channels needed yet: one part = one instance (each matrix/encoder its own part).
  Channels only when one device carries N same inputs (joystick axes) -> with the P3/P5 wire step.
- Left of P2: encoders. Their hardcode (kb_input REL code -> encoder index) is input ingress = P4.
- 2026-10-22 P4 step 1 DONE: fw f22da4a (ENCODER class 6, gpio-qdec adapter, remappr_part_class_rank, ui_raw.src,
  kb encoder by device not REL code, per-encoder accumulators, PART needs only REMAPPR, PART_MAX 6),
  client bb9898f. Twister 1618 incl. part_encoder; images kb dk/radio/promicro/proto, rig nucleo_u5a5zj_q tier0
  (qdec_part_0), mouse, joystick, dongle all build. Encoder HW turn-test on the nucleo rig NOT done (needs user).
  Found: client emitEncoders gives every encoder INPUT_REL_WHEEL (fw now ok) and its warning text says rotation is
  not wired (stale). KB_NUM_ENCODERS still counts gpio_qdec in kb_internal.h (compile-time; next step).
- P4 next: mouse buttons/wheel REL hardcode (app/mouse main.c:339-362), caps from registry (caps_dt list),
  UI services started by hand -> modules.
- 2026-10-22 P4 step 2 DONE fw f2e6f5e (twister 1620, kb dk + nucleo_u5a5zj_q, mouse, joystick build): `remappr_part_class_count(cls)`; keyboard `kb_num_encoders()` = ENCODER
  part count (KB_NUM_ENCODERS gpio_qdec macro gone; detent slots = PART_MAX); `remappr_caps_runtime` ORs a
  class->cap table over registered parts; caps_dt gpio_qdec line dropped. Mouse BTN->HID bit / REL->field map
  left alone on purpose: it is the HID report contract for standard input codes, not a per-part list.
- 2026-10-22 user answers to §5: (1) YES fold joystick shaping + matrix timing + mouse CPI range into part
  settings (personality tables keep only meaning; old tables read one release); (2) PART ns keeps 0x0A, ns_version
  0 -> 1; (4) exported board JSON carries saved part descriptors.
- 2026-10-22 P4 step 3 (modules start everything, no wire): `remappr_modules_start(personality)` in role_mgr_svc
  (caps = remappr_caps_runtime()); haptic + oled are REMAPPR_MODULE_DEFINEs (required+request = CAP_HAPTIC /
  CAP_DISPLAY, caps come from CAPS_FROM_BUILD); rgb_led_module always compiled; HAPTIC_SVC/OLED/RGB_LED select
  MODULE_MGR; ROLE_MGR_SVC selects CAPABILITIES_DT. keyboard (legacy main: after transports, before rgb seed;
  BOOT_SEQUENCE already ran them) + cluster_node call it instead of hand inits; keyboard Kconfig ROLE_MGR_SVC
  default y, cluster prj.conf. kb_rgb_boot_seed no longer inits RGB (set() is state-only before init).
  NOT modules (on purpose): status_led + slider stay SYS_INIT (self-starting, hardware-gated); ui_input purge is
  the consumer's readiness, not a service start; OTA needs app ops; part_start stays a direct call in
  kb_config/device_config because config apply needs defaults first (the part module is then a no-op).
  Mouse CPI range: already resolved in code — dpi_range() prefers the part descriptor; remappr,mouse cpi-min/max
  only apply to a sensorless (software-scaled) build. Nothing to remove.
