<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Sensor settings, generic — plan v1

Status: **approved 2026-10-16 with every recommended ruling (§9); step 1, the
firmware, built and verified on the DK (§10).** Ruled too: defaults live in the
JSON config (§4b). Steps 2-4 (client, app, spec) remain.

Goal: a mouse (or any device with a motion sensor) shows and stores the
settings **its sensor has**, and nothing else. Adding a sensor later means
writing one adapter file that lists its features. The wire, the config table,
the client and the app stay as they are: they read the list.

This is the per-firmware capability rule applied to sensors: a feature the
adapter lists is supported, an absent one is not, and nothing keeps a global
table of which sensor can do what.

## §0 Fit with the universal firmware

The firmware is one universal image whose behaviour the active config decides
(universal_modular_firmware_architecture_plan.md): hardware module → generic
event → personality binding → output, only the modules the config needs
running, every config validated against what the board has. Sensors follow
the same rules:

- **A sensor is a hardware module, not a mouse part.** It reports generic
  motion (Zephyr input events, as today); the personality decides what the
  motion means (pointer for a mouse, a trackball's pointer on a keyboard, a
  touchpad on a gamepad later).
- **Sensors of every class share one framework.** An adapter states its class
  (pointer, touch, IMU, analog) along with its settings, so an IMU's sample
  rate or a touchpad's sensitivity later uses the same verbs, table and UI.
- **The framework is a runtime module.** It registers with the module manager
  (`REMAPPR_MODULE_DEFINE`, `required_caps` from the adapter's class:
  `REMAPPR_CAP_POINTER` for the PAW3395) and runs only when the active config
  asks for it; a board without a sensor never starts it.
- **Nothing is fixed in the build that the config can say.** The adapter
  states what the hardware can do; the JSON config sets the defaults (§4b);
  the pushed config sets the values; the app sets them live. Resolution and
  read pace are sensor settings like any other, driven by the personality.
- **Validated before it runs.** A config naming a sensor the board does not
  have, a setting its adapter does not list or a value outside its range is
  refused at VALIDATE_CONFIG, before commit, as every table is.

## §1 What exists

- **DPI** is already generic and stays where it is: `TBL_MOUSE` (cpi, v3 DPI
  stages), MOUSE namespace `GET_MOTION_CONFIG` / `SET_DPI` (range from the
  board's `remappr,mouse` node), DEVICE actions (stage step, set, sniper). The
  sensor takes the DPI in hardware through `app/mouse/src/mouse_sensor.c`.
- **Report rate** is generic (`GET_RATE_LIMITS` / `SET_REPORT_RATE`); the sensor
  read pace follows it.
- **Everything else the PAW3395 can do** (lift cut-off and its calibration,
  angle snap and tune, performance modes, rest modes and timings, readings) is
  reachable only from the driver API, devicetree defaults and the bench shell
  (docs/plans/paw3395-driver-plan.md §7).
- `mouse_sensor.c` names the PAW3395 in an `#if`; a second sensor would add a
  second branch. That goes away (§6).

## §2 Model

A sensor adapter publishes three lists. Every entry carries a **well-known id**
from a shared, append-only registry (§5), so the app can label it, plus enough
type information that the app can still render an id it does not know yet
(with the adapter's short fallback name).

**Settings**: things with a value.

| type | value | descriptor carries |
|---|---|---|
| BOOL | 0 / 1 | default |
| INT | i32 | min, max, step, unit, default |
| ENUM | u8 option code | up to 8 option codes, which ones need a procedure first, default |

Flags per setting: ADVANCED (folded away in the UI), NEEDS_PROCEDURE (the value
or an option is valid only after a procedure, e.g. "calibrated" lift),
PERSONALITY (set by the personality's own feature, not shown as a sensor
setting: RESOLUTION is driven by the mouse's DPI and stages, READ_PERIOD by
the report rate).

**Procedures**: guided multi-step jobs (lift calibration today). A procedure
has phases; the app shows each phase's prompt (from the registry, by procedure
and phase) and a progress bar when the phase counts. Steps: BEGIN, NEXT (end
this phase), CANCEL, RESET (forget a stored result). The device reports state
(idle / running / done / failed), phase, progress / total and a result code.
A result lives **per unit** in the device's settings storage (like the
joystick calibration), never in the config: it belongs to this sensor on this
surface.

**Metrics**: read-only live readings for a meter: surface quality, lifted, and
the like. Each has an id, a value and a max.

### PAW3395 adapter, v1 content

| kind | id | type / range | from |
|---|---|---|---|
| setting, personality | RESOLUTION | INT 50..26000 cpi, step 50 | §8.2 |
| setting, personality | READ_PERIOD | INT 125..1000000 us | driver pacing |
| setting | LIFT_CUTOFF | ENUM 10 (1 mm), 20 (2 mm), 0 (calibrated; needs LIFT_CALIBRATION) | §7.4, §7.5.2 |
| setting | ANGLE_SNAP | BOOL | §8.2 |
| setting | ANGLE_TUNE | INT -30..30 deg, step 1 | §8.2 |
| setting | PERFORMANCE_MODE | ENUM high performance, low power, office, corded gaming | §7.3 |
| setting | STAY_AWAKE | BOOL (rest modes off) | §8.2 |
| setting, advanced | RUN_DOWNSHIFT_MS, REST1_PERIOD_MS, REST1_DOWNSHIFT_MS, REST2_PERIOD_MS, REST2_DOWNSHIFT_MS, REST3_PERIOD_MS | INT ms, datasheet ranges; the device snaps to what the registers can hold and reads back the applied value | §7.6 |
| procedure | LIFT_CALIBRATION | phase 1 "move over the whole surface" (manual, NEXT ends it), phase 2 "keep moving" (counts 3000 bursts, ends itself) | §7.5.1, §7.5.1.1 |
| metric | SURFACE_QUALITY | SQUAL, max 182 | §8.2 |
| metric | LIFTED | 0 / 1 | Motion |
| metric | SHUTTER | raw | §8.2 |

Not exposed: axis swap / invert (TBL_MOUSE flags already do it for every
sensor), ripple control (the driver turns it on from 9000 cpi as §8.2 asks),
frame grab, Chip_Observation, shutdown and registers (bench shell only).

## §3 Wire: SENSOR namespace (0x0A)

A new personality-neutral namespace, like INPUT: a keyboard with a trackball
sensor uses the same verbs as a mouse. Served only through the UCH router,
manifest-listed while at least one adapter is registered, **ns_version 0
(provisional)** until the layouts freeze. Every verb names the sensor by
index, so a two-sensor device works. Reads are plaintext-open and fit the
48-byte unsealed chunk; sets are sealed and fit 16 bytes. All little-endian.

| op | verb | arg | reply |
|---|---|---|---|
| 0x01 | GET_SENSORS | u8 first | u8 ver(=1), u8 total, u8 n, n × {u8 index, u8 class, u16 model_id, u8 settings, u8 procedures, u8 metrics, u8 name_len, name ≤ 12} (two fit a reply; ask again from `first` + n) |
| 0x02 | GET_SETTING | u8 sensor, u8 i (list position) | u8 ver, u8 id, u8 type, u8 flags, u8 unit, i32 value, i32 default, then INT: i32 min, i32 max, i32 step; ENUM: u8 n, n × u8 code, u8 needs_procedure_mask; then u8 name_len, name ≤ 12 |
| 0x03 | SET_SETTING | u8 sensor, u8 id, i32 value | i32 applied (snapped) |
| 0x04 | GET_PROCEDURE | u8 sensor, u8 i | u8 ver, u8 id, u8 phases, u8 flags (HAS_RESULT), u8 name_len, name ≤ 12 |
| 0x05 | RUN_PROCEDURE | u8 sensor, u8 id, u8 step | the status below |
| 0x06 | GET_PROCEDURE_STATUS | u8 sensor, u8 id | u8 ver, u8 state, u8 phase, u16 progress, u16 total, u8 result, u8 flags (bit0 HAS_RESULT) |
| 0x07 | GET_METRICS | u8 sensor | u8 ver, u8 n, n × {u8 id, i32 value, i32 max} |

SET_SETTING is **live until the next COMMIT, not stored** (the joystick
model): the app previews a change at once, and Save pushes the config, whose
TBL_SENSOR then holds it. Errors: ERR_ARG for an unknown sensor, id or option,
or a value the adapter refuses; ERR_STATE for "calibrated" before a passed
calibration, or a procedure step out of order.

The status's `flags` byte (added 2026-10-16, after the first 8 bytes, so the
version stays 1) says whether the procedure's result is stored now: bit0
HAS_RESULT is the adapter's `has_result`, the same check that gates the
procedure's options. A result restored at boot reads IDLE with HAS_RESULT
set; RESET clears it, CANCEL keeps it. The subsystem fills it; an adapter
leaves it 0. A reader that gets 8 bytes (older firmware) does not know.

## §4 Config: TBL_SENSOR (29)

    (table frame version 1)
    u8  count
    u8  reserved (0)
    repeat count: u8 sensor, u8 id, u16 reserved (0), i32 value

VALIDATE_CONFIG checks every entry against the sensors present: an unknown
sensor, a setting its adapter does not list, an option it does not offer or a
value outside the range refuses the config (ERR_BOUNDS) before commit, as
every table is validated. On activate the entries are applied, snapped to
what the hardware holds as SET_SETTING does. An absent table leaves the sensor on its devicetree defaults. The
compiler writes the settings the document names, checked against the
connected device's descriptor when there is one (an unsupported one is a
compile warning and is left out); the device's validation is the last word.
No shared list of what a sensor supports exists anywhere.

## §4b Defaults from the JSON config (ruled 2026-10-16)

The product's defaults are written once, in the JSON config, by registry
name (an enum by option name or code, an INT by number, a BOOL as a boolean):

    "node": {
      "personality": "mouse",
      "sensor": {
        "defaults": {
          "liftCutoff": 20,
          "angleSnap": false,
          "performanceMode": "corded",
          "stayAwake": true
        }
      }
    }

- **Build**: the `remappr-board` compiler writes them on the sensor's node as
  one generic property, `remappr,setting-defaults = <ID VALUE ...>`, with the
  ids from `include/dt-bindings/remappr/sensor.h` (the same registry). To emit
  the node at all, the board section gains `board.sensor` (part, bus, chip
  select, motion and reset pins), an `emitSensor` beside `emitEncoders` /
  `emitRgb`; today the DK's sensor node is written by hand.
- **Device**: at power-up the subsystem applies the adapter's built-ins (the
  datasheet's power-up state), then the node's `remappr,setting-defaults`; an
  id the adapter does not list, or a value out of its range, is logged and
  skipped (a board-build mistake the board compiler checks first). Those
  values are what
  GET_SETTING reports as `default`. In force, lowest first: built-in, node
  default, TBL_SENSOR, a live SET until COMMIT.
- **Push**: the blob compiler writes the defaults, with the document's own
  values on top, into TBL_SENSOR, so firmware not built from this JSON still
  runs them.
- **App**: each setting shows its default (the document's when it has one,
  else the device's); Reset drops the value the user set, Reset all drops
  every one. For a mouse configured by its device document, that document
  holds only the user's values; its defaults come from the device.

## §5 Registry (append-only, `include/remappr/sensor.h`)

Setting ids, option codes (per setting: lift in tenths of a millimetre,
0 = calibrated; performance modes 0-3), units (none, ms, deg, mm/10, %),
procedure ids, phase prompts, metric ids. Wire-frozen once shipped, like the
namespace registry. The client mirrors it as an enum for labels, never as a
list of what a sensor supports.

## §6 Firmware shape

| where | what |
|---|---|
| `include/remappr/sensor.h` | the adapter contract (class, settings, procedures, metrics, and the hooks get, set, run, status, read) and the registry enums |
| `include/dt-bindings/remappr/sensor.h` | the same ids for devicetree (`remappr,setting-defaults`) |
| `lib/sensor/` + `tests/sensor/` | pure C, tests first: descriptor and reply encoding, TBL_SENSOR codec, validation against a descriptor, snapping |
| `subsys/remappr/sensor/` | `REMAPPR_SENSOR_DEFINE(name, &adapter)` (an iterable section, as modules are); the runtime module; SENSOR verbs; TBL_SENSOR validate + apply; live values until COMMIT; DT defaults at start; per-unit procedure results in settings (`remappr/sensor/<i>/…`); `remappr_sensor_set(index, id, value)` for personalities |
| `drivers/input/remappr_paw3395_sensor.c` | the PAW3395 adapter: its tables and the hooks onto the driver calls that exist today. The driver itself does not change |
| `app/mouse` | `mouse_sensor.c` names no part any more: it finds the pointer sensor that lists RESOLUTION / READ_PERIOD in the registry, and the DPI feature and the report rate set them through `remappr_sensor_set`. The DPI range comes from the sensor's RESOLUTION entry; the board's `remappr,mouse` range stays only for a sensor scaled in software |
| `tools/control_cli` | `sensors`, `sensor-get`, `sensor-set`, `sensor-cal`, `sensor-metrics` |
| Kconfig | `REMAPPR_SENSOR` (on when any adapter is), `REMAPPR_SENSOR_MAX` (sensors per device) |

Adding a sensor later: its driver, one adapter file with its table, a
binding. Nothing else changes.

## §7 Client, app, builder

The client already holds the right rule: `ControlFieldSupport` says "the
adapter's table IS its capability" (`src/devices/types.ts`). What is not
generic yet is the sensor itself: `SensorBinding` is a fixed `{stages, active,
poll, lod, snap, motionSync}` and `SensorSpec` a fixed `{dpi range, maxStages,
pollRates, lods}`. The Remappr mouse lists only `stages` and `poll`
(`mouseControls.ts` `mouseCatalog`), the demo mouse all six; the app's sensor
inspector (`ControlInspector.tsx` SENSOR) draws stages, poll and a tracking
block (lod, snap, motion sync), each field only when `can(field)`.

**Client** (remapprClientFirmware):

- Types: `SensorBinding` keeps `stages`, `active`, `poll` (every mouse has
  them) and gains `settings: Record<string, number | boolean>` keyed by
  registry name (`liftCutoff`, `angleSnap`, …); `lod`, `snap`, `motionSync`
  move into it. `SensorSpec` keeps the DPI range, stages and rates and gains
  `settings`, `procedures`, `metrics`: the descriptor as read, each entry
  `{name, label, type, unit, min, max, step, options, advanced, default}`
  (the `DeviceNumberField` / `LinkKnobField` shape, with the device's range
  winning as `linkKnobRange` does).
- Wire: `SensorVerb` + parsers in `protocol.ts` (version byte first, longer
  replies read by length, as `parseAxisConfig` does); `sensor.ts` with a
  `buildSensorApi(rpc, {targetNode, writable})` facade in the joystick style
  (`guard()` on SETs for a read-only view); `servesSensor` strict (namespace
  0x0A listed). `SensorApi` on `KeyboardService` beside `joystick`.
- Mouse: `mouseCatalog` adds `settings` to `fields.sensor` and fills the
  spec from the descriptor; `applyMouseBinding` puts a setting into the
  draft and previews it with SET_SETTING (as `stageRate` stages the rate);
  `commit()` writes the document as today.
- Document: a `sensor` section in `remappr.device` (`config/device.ts`), owned
  by the mouse personality (a keyboard with a sensor later), `{settings}` by
  registry name. `buildRemapprDeviceBlob` writes TBL_SENSOR (29) from it,
  `decodeMouseTables`' sibling reads it back. Unknown names are kept in the
  document and not compiled.
- JSON config: `node.sensor.defaults` in `schema.ts` / `types.ts` (a registry
  name with a value its registry type allows), documented in
  `docs/json-config.md`; `board.sensor` for the part and pins, and
  `emitSensor` in `compilers/remappr/boardHardware.ts` writing the node
  with `remappr,setting-defaults` (§4b).
- Registry mirror: `sensorRegistry.ts` with the ids, option codes, units,
  labels, phase prompts. Labels only; an id it does not know renders from its
  descriptor with the device's fallback name.
- Demo: the demo mouse publishes a descriptor in the same shape, so demo and
  device run the same UI; its low / mid / high LOD becomes LIFT_CUTOFF options,
  `snap` ANGLE_SNAP, `motionSync` MOTION_SYNC (a registry id the PAW3395
  adapter does not list yet: motion sync off SOF is still deferred).

**App:**

- Sensor inspector: the tracking block becomes a loop over
  `catalog.sensor.settings`, each by type (BOOL → `SwitchSettingRow`, INT →
  `NumberSettingRow` with unit, ENUM → segmented control); ADVANCED ones
  under a disclosure. Saved through `setBinding` and the header Save, like
  every binding.
- Device settings (`DeviceSettings.tsx` PANELS, mouse): a Sensor section with
  the procedure runner (phase prompt, progress, Next / Cancel, result; lift
  calibration today) and a surface-quality meter from the metrics while it is
  open. Procedures belong to the unit, as joystick calibration does, so a save
  never replaces them. `deviceForm.ts` `withSections` learns `sensor` (today
  it copies only dongle / mouse / radio).
- Through a dongle: read-only, as the joystick node view is.

**Builder**: nothing in v1 (it authors geometry only). A captured descriptor in
the document, for offline editing, can come later.

## §8 Steps

1. Firmware: `lib/sensor` + tests; `subsys/remappr/sensor` (registry, verbs,
   TBL_SENSOR, live values, results, `remappr,setting-defaults`); PAW3395 adapter; `mouse_sensor.c` onto
   the registry; control_cli verbs. Gates: twister, mouse for the DK and
   native_sim. HW on the DK: list, every setting set + read back, the
   calibration through the verbs, TBL_SENSOR survives a reboot.
2. Client: types, codec + tests, SensorApi, mouseControls / mouseService,
   compiler + tests, `node.sensor.defaults` + `board.sensor` + `emitSensor`,
   registry mirror, demo descriptor.
3. App: generic sensor inspector, procedure runner, meter; docs (Mice &
   controllers guide, device-document reference).
4. Spec: SENSOR namespace and TBL_SENSOR in the client spec.

## §9 Rulings needed

1. **Where a sensor's features are declared**: a C table in its adapter,
   self-registering (recommended: it can carry the hooks and the semantics),
   or devicetree properties (can only state values, not what they mean).
2. **Namespace**: a new personality-neutral SENSOR (0x0A, recommended, so a
   keyboard's trackball shares it) or more MOUSE verbs (0x05+).
3. **Live changes**: live until COMMIT, saved by the config (recommended,
   like the joystick), or stored at once like SET_DPI's live override.
4. **Rest timings**: exposed as ADVANCED settings (recommended) or left to
   devicetree only.
5. **DPI range**: from the sensor's RESOLUTION entry, the board's node only for
   software scaling (recommended, §0: nothing fixed that the hardware can
   say), or kept on the board's `remappr,mouse` node for v1.

## §10 Built (step 1, firmware, 2026-10-16)

| where | what |
|---|---|
| `include/dt-bindings/remappr/sensor.h` | the registry: classes, setting ids, option codes, procedures, metrics |
| `include/remappr/sensor.h`, `lib/sensors/settings/` | descriptors, value check / snap / gating, TBL_SENSOR entry check, every reply encoder |
| `lib/config_blob/decode_sensor.c` | TBL_SENSOR (29) decode |
| `subsys/remappr/control/include/remappr/control.h`, `subsys/remappr/control/control_sensor.c` | NS_SENSOR 0x0A (seven verbs, ns_version 0), `CAP_SENSOR` (1 << 16), the manifest, both router paths |
| `include/remappr/sensor_registry.h`, `subsys/remappr/sensor/` | `REMAPPR_SENSOR_DEFINE`, the subsystem (settle, defaults, live values, config check and apply, per-unit results in `remappr/sensor/<i>/<proc>`), a module entry for the unified boot path |
| `subsys/remappr/device_config`, `app/keyboard_node` | every image: the store gate runs the sensor check, activate applies TBL_SENSOR, init starts the subsystem and wires the verbs |
| `drivers/input/remappr_paw3395_sensor.c`, `dts/bindings/remappr,sensor-settings.yaml` | the PAW3395 adapter (13 settings, 2-phase lift calibration, 4 metrics); `remappr,setting-defaults` on any sensor node |
| `tools/control_cli` | `sensors`, `sensor-get`, `sensor-set`, `sensor-cal`, `sensor-metrics`; `make_mouse_blob.py --sensor` |

Kconfig: a sensor driver selects the hidden `REMAPPR_SENSOR_ADAPTERS`;
`REMAPPR_SENSOR` follows wherever the control plane is; the adapter builds
when both its driver and the subsystem do. No list of parts anywhere.

Gates: twister 80/80 configurations, 1589 cases (new suites sensor_settings,
sensor_svc; SENSOR cases in control and config_blob); mouse for the DK and
native_sim, keyboard, joystick and dongle for the DK, no new warnings.

On the DK (mouse image + `tests/hil/mouse/sensor_defaults.overlay`):

- `sensors` lists the PAW3395 (pointer) with every setting, its value and
  default, the lift calibration and the four readings; the overlay's
  stay-awake 1 and angle-tune 3 came up as value and default.
- Live sets read back as the hardware took them (rest2 50 ms snapped to 52,
  rest1 period 7 rescaled its downshift); "calibrated" before a calibration
  and RESOLUTION answer ERR_STATE, an out-of-range value ERR_ARG.
- MOUSE `GET_MOTION_CONFIG` reports the sensor's 50..26000 / 50 DPI range.
- A config with TBL_SENSOR (lift 2 mm, tune -5) applied, ended the live
  values, and came back after a reset; one naming a missing sensor, a
  personality setting or an out-of-range value was refused at VALIDATE; one
  without TBL_SENSOR put every setting back to its default.
- Lift calibration over the verbs: phase 1 ~38 s, phase 2 counted 3000 in
  ~4 s, done; "calibrated" set (cal 14 0c 30 in the driver); after a reset the
  result was restored from settings; RESET forgot it and dropped the lift
  back to 1 mm. With no movement, phase 1 fails as it should.

## §11 Built (steps 2–4, client, app and spec, 2026-10-16)

| repo / commit | what |
|---|---|
| client f3cba21 | step 2: NS SENSOR codec (a parser per reply), `sensorRegistry.ts` (names and labels only), `buildSensorApi` / `servesSensor` and `service.sensor` on the mouse and its node view; `SensorBinding.settings` and `SensorSpec` {settings, procedures, metrics}; the mouse catalog offers what the pointer sensor describes, previews with SET_SETTING and stages the document's `sensor` section; TBL_SENSOR in device blobs; `node.sensor.defaults` and `board.sensor` (`emitSensor` → `remappr,setting-defaults`) |
| client 872ef93, aae0c99 | the demo mouse's sensor (`DemoSensor`: settings, two-phase calibration, readings); a refused gated option names the procedure to run |
| app 1a15df5, 15d77c9 | step 3: the sensor inspector draws what the sensor describes (BOOL / INT / ENUM, advanced folded); the mouse settings page keeps the sensor section |
| app 0e319aa, d4c1bf4 | Device settings → Sensor: live readings and the procedure runner; the Mice & controllers guide |
| client 5c53ee6 | step 4: SENSOR and TBL_SENSOR in the client spec |
| fw 0f9e7bf, client cb49ce7, app 60af0b2 | the status's `flags` byte (bit0 HAS_RESULT, §3): a result restored at boot reads IDLE with it set; the runner says a result is stored and offers Forget only then |
| client 7287e0e, app 3f8686e, remappr-ui 2571a3e | `SensorSpec.index`; the inspector greys out an option whose procedure has no stored result, kept current by a shared results store |

Checked on the DK mouse through the client stack: 23/23 (catalog, live
preview, discard, save with TBL_SENSOR, reset survival, gated refusal,
calibration, readings), then 13/13 for the status flag (no result → refused;
calibration → stored; reboot → restored; cancel keeps it; forget clears it,
across a reboot).

Not built, by design: motion sync (the PAW3395 adapter does not list
MOTION_SYNC; off-SOF sync is deferred), a captured descriptor in the builder
for offline editing (§7), and a frozen SENSOR layout (`ns_version` stays 0).
