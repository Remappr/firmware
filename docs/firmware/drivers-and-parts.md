<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Input drivers and parts

A **part** is one piece of hardware an image carries: a key matrix, a motion
sensor, an encoder, a set of analog axes, a slider. Every part plugs in the
same way: a driver, an adapter that describes the part as data, and its
devicetree binding. Nothing else in the firmware names a part.

## Input drivers (`drivers/input/`)

Each driver is a self-contained directory with its own `CMakeLists.txt` and
`Kconfig`, pulled in by `drivers/input/CMakeLists.txt` and
`drivers/input/Kconfig`. A driver that exposes an API to the rest of the tree
keeps its header in its own `include/remappr/`.

| Directory | Hardware | Driver | Part adapter | Public header |
| --- | --- | --- | --- | --- |
| `kbd_matrix/` | GPIO key matrix (`remappr,kbd-matrix`); diode direction read at runtime | Remappr | `remappr_kbd_matrix_adapter.c` | `kbd_matrix.h` |
| `paw3395/` | PAW3395 optical motion sensor (SPI) | Remappr, plus a bench shell | `remappr_paw3395_adapter.c` | `paw3395.h` |
| `slider/` | Analog slider on an ADC wiper (`remappr,slider`) | Remappr | `remappr_slider_adapter.c` | `slider_input.h` |
| `analog_axis/` | Joystick axes (Zephyr `analog-axis`) | Zephyr's stock driver | `remappr_analog_axis_adapter.c` | `part_axes.h` |
| `qdec/` | Rotary encoders (Zephyr `gpio-qdec`) | Zephyr's stock driver | `remappr_qdec_adapter.c` | none |

Drivers enable themselves from devicetree: a driver's Kconfig option defaults
to `y` when a node with its compatible is present (`DT_HAS_..._ENABLED`), and
the adapters for Zephyr's stock drivers follow the stock driver's option. The
drivers report through Zephyr's input subsystem, so the images consume them
like any other input device. Pure protocol code that needs no Zephyr (for
example the PAW3395 register protocol) sits in `lib/`.

## The part subsystem

The pure model is `lib/parts` (descriptor meaning, value and config checks,
reply encoding). The Zephyr side is `subsys/remappr/part`, with its API in
[`part_registry.h`](../../subsys/remappr/part/include/remappr/part_registry.h).

**Registration.** An adapter registers one entry per devicetree instance with
`REMAPPR_PART_DEFINE`, at file scope:

```c
REMAPPR_PART_DEFINE(paw3395_part_0,
		    .desc = &paw3395_desc,
		    .dev = DEVICE_DT_INST_GET(0),
		    .api = &paw3395_part_api);
```

The macro places the entry in an iterable section and allocates the part's
state, so an image holds exactly as many part slots as it has parts.

**Descriptor.** `struct remappr_part_desc` is data: the part's class (matrix,
pointer, encoder, axes, slider, ...), model id, channel count, and its tables
of settings, procedures, metrics and I/O.

- **Settings** are typed values with a range, unit and default (resolution,
  read period, debounce, invert, deadband, curve). A setting flagged
  per-channel has one value per channel.
- **Channels** let one part carry N identical units: six analog axes, a row
  of LEDs. A single-unit part only sees channel 0.
- **Procedures** are multi-step actions run from the app, such as a lift or
  axis calibration. The subsystem tracks their status and progress.
- **Metrics** are live readings for diagnostics.

**Adapter API.** `struct remappr_part_api` maps registry ids onto the driver's
own calls. `ready`, `get` and `set` are required; `run`, `status`, `metrics`,
`result_export` / `result_import`, `suggest`, `power`, `off_wake`,
`prepare_off` and `cancel_off` are optional.

**What the subsystem does for every part:**

1. Settles it once the adapter reports ready: reads each setting's current
   value as its default, applies the board's `remappr,setting-defaults` and
   `remappr,channel-defaults` over it, then applies the active config's part
   table.
2. Validates a pushed config's part entries before the config is committed,
   and applies them when it is. A setting the config leaves out returns to its
   default.
3. Serves the PART control namespace: list parts, get and set settings, run
   procedures, read status, metrics and I/O. A live `SET_SETTING` lasts until
   the next config commit.
4. Keeps procedure results per unit. A finished calibration belongs to this
   sensor, not to a config, so it is stored in the settings store under a
   stable key (`remappr/part/<class>-<model>-<n>/<channel>/<procedure>`) and
   handed back to the adapter at start (`CONFIG_REMAPPR_PART_RESULTS`).
5. Takes parts through power levels and system off, asking each part which
   pins wake the device and which outputs must be held.

The wire format is frozen in [PART namespace v1](../protocols/part-wire-v1.md)
(namespace id `0x0A`, named `REMAPPR_NS_SENSOR` in code). The design is in the
[part interface design](../design/part-interface-design.md).

## Adding an input driver

1. Add a devicetree binding under `dts/bindings/` (or reuse a Zephyr one).
2. Create `drivers/input/<name>/` with `CMakeLists.txt`, `Kconfig` and the
   driver source. Default the Kconfig option to `y` on
   `DT_HAS_<COMPAT>_ENABLED`, and depend on `INPUT`.
3. Put any public header in `drivers/input/<name>/include/remappr/`; the build
   adds it to the include path and rejects a header name already in use.
4. Add `add_subdirectory_ifdef(...)` to `drivers/input/CMakeLists.txt` and an
   `rsource` line to `drivers/input/Kconfig`.
5. Keep register-level protocol logic that needs no Zephyr in a `lib/` module
   with its own `native_sim` suite.
6. Describe the hardware in the board or shield devicetree. Never put pins or
   bus numbers in C.

## Adding a part adapter

1. Write `remappr_<name>_adapter.c` next to the driver. Define a
   `remappr_part_desc` (class, model, settings and procedures) and a
   `remappr_part_api` with at least `ready`, `get` and `set`.
2. Register each instance with `REMAPPR_PART_DEFINE`, usually through
   `DT_INST_FOREACH_STATUS_OKAY`. Use `REMAPPR_PART_DT_INST_DEFAULTS` to pick
   up the board's setting defaults, and `REMAPPR_PART_SETTINGS_FIT` to check
   the settings table fits the subsystem's per-part state.
3. In Kconfig, `select REMAPPR_PART_ADAPTERS` (and `REMAPPR_PART`, plus
   `REMAPPR_PART_RESULTS` if a procedure result must survive a reboot).
4. Use [`remappr_qdec_adapter.c`](../../drivers/input/qdec/remappr_qdec_adapter.c)
   as the smallest example (identity only, no settings) and
   [`remappr_slider_adapter.c`](../../drivers/input/slider/remappr_slider_adapter.c)
   for settings, a calibration procedure and a stored result.
5. New class, setting or procedure ids go in the shared registry
   ([`include/dt-bindings/remappr/sensor.h`](../../include/dt-bindings/remappr/sensor.h))
   and are mirrored in the host tools, so the app can name them.
