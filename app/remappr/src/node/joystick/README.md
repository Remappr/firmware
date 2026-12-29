<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# joystick

A standalone gamepad or flight stick (docs/plans/input-layout-joystick-plan.md §4).
Zephyr input events — buttons from `gpio-keys`, axes from the `analog-axis`
driver — feed `lib/joystick`, which builds one 17-byte HID report (32
buttons, an 8-way hat, six 16-bit axes) and sends it over USB when it changes.
It enumerates as "Remappr Joystick" (1209:0004), with the Gamepad usage, or
Joystick when the board's input layout says `INPUT_FORM_FLIGHTSTICK`.

Each analog input goes raw count → calibration (min, centre, max) → inner and
outer deadzone → response curve (linear, aggressive, relaxed, precise) →
invert, onto the report axis its config maps it to. A button runs its bound
action (`TBL_ACTION_BINDING`: a gamepad button, a hat direction, or an axis
held at a value), else its default: a d-pad direction moves the hat, any other
button reports its position + 1. A button's position is its place among the
`gpio-keys` children.

It is configured by a pushed config (a `remappr.device` document with
`personality: "joystick"`, compiled to `TBL_PERSONALITY` + `TBL_JOYSTICK` +
`TBL_ACTION_BINDING`). Calibration belongs to the stick, not the config: the
JOYSTICK verb `CALIBRATE` captures it (begin, sweep, centre, finish) and it is
kept in its own settings key, so a COMMIT never resets it. `SET_AXIS_MAP` and
`SET_DEADZONE` are live tweaks for trying a setting: not stored, dropped by
the next COMMIT. `GET_AXIS_STATE` and `GET_AXIS_CONFIG` read the live state
and the config. The JOYSTICK namespace is provisional (manifest ns_version 0).

The same code gives a keyboard
[gamepad controls](../../../README.md#gamepad-controls-on-a-keyboard); the rest of this
page is about a joystick on its own.

## Behaviors on the buttons

With the default `Standard` preset (`REMAPPR_NODE_ENGINE_PRESET`, see
[`../engine/README.md`](../engine/README.md)) a config may carry a keymap for
the buttons: layers, keys and modifiers, media keys, tap-hold and stored
macros run through the behavior engine. A button keeps its default (hat or button) when the
config has no keymap, when its cell is transparent down to the base layer, or
when no layer binds it; `&block` disables it. A direct action
(`TBL_ACTION_BINDING`) wins over the keymap. Keys, media keys and system
control need a route to a host: the keyboard interfaces in the board's
devicetree (`hid_kbd`, `hid_consumer`, `hid_sysctrl`), the 2.4 GHz dongle or a
cluster coordinator; without one GET_BEHAVIORS reports the output missing and
a config that uses it is refused. `Minimal` builds the engine out (0.1.0
behavior).

## Encoders and sliders

A keymap may bind every `gpio-qdec` and `remappr,slider` in the devicetree, per
layer (rules: [`../engine/README.md`](../engine/README.md)). An encoder without a
binding does nothing; a slider without one does its devicetree `function`.

## In a cluster

With `node_bus_member.conf` and an upstream port in the devicetree the joystick is a
member of a wired cluster: its gamepad becomes part of the coordinator's
([universal device model](../../../../../docs/plans/universal-device-model.md) §9.2).
That takes a coordinator with the gamepad interface (`remappr/gamepad-hid.dtsi`). Under
any other, or with the wire off, the joystick is alone on its own USB or dongle link.
What is held when the link changes goes to the new host too. On the nRF52840 DK the port
is uart1 (`tests/rigs/node_bus/nrf52840dk_member.overlay`: D0 RX, D1 TX):

```sh
west build -p always -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=joystick \
	-DREMAPPR_FLASHMAP=nrf52840dk -Dremappr_EXTRA_CONF_FILE=node_bus_member.conf \
	"-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/joystick/nrf52840dk.overlay;../../tests/rigs/node_bus/nrf52840dk_member.overlay"
```

## Lights and haptics

With `CONFIG_REMAPPR_RGB_LED` and an LED device the joystick shows the lights of its
config (`TBL_LIGHTING`, `TBL_RGB`: LED n takes the color of button n) at boot and
on a push, or a dim rainbow without any; `&light` keys and lighting actions change
them. With `CONFIG_REMAPPR_HAPTIC_SVC` a button may play a haptic effect
(`&haptic`). In recovery the stored lights do not run.

## BLE and safe mode

With the `remappr-ble` snippet the joystick also reports the keys and media keys
its buttons are bound to over BLE, and takes a config there. The gamepad report
itself has no BLE form yet. On a board with a `safe-boot` button it has
[safe mode](../../../../../docs/standards/safe-mode-and-config-slots.md), as the
mouse does.

## Hardware

Any Zephyr board with a USB device controller, ADC channels for the axes and
GPIOs for the buttons, described in the board overlay:

- `hid_gamepad` (17-byte IN report) and `hid_ctrl`, the control interface;
- an `analog-axis` node, one child per analog input, with the driver passing
  raw counts through (`in-min = out-min`, `in-max = out-max`, no deadzone):
  the joystick does its own calibration with a centre;
- `gpio-keys` children for the buttons, d-pad last;
- a `remappr,input-layout` node (form, where each input sits) for the app;
- the `config_a` / `config_b` partitions.

On the nRF52840 DK (bench rig `tests/rigs/joystick/nrf52840dk.overlay`): stick X and Y on
Arduino A0 / A1, the stick click on D2, a d-pad on D3–D6 (up, down, left,
right), and the DK's four buttons as A, B, X and Y. Switches go to GND; the
pins are pulled up, so whatever is not wired reads released.

## Build

```sh
west build -p always -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=joystick \
	-DREMAPPR_FLASHMAP=nrf52840dk \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/joystick/nrf52840dk.overlay
```

App options: `REMAPPR_JOYSTICK_EVENT_QUEUE_DEPTH`,
`REMAPPR_JOYSTICK_BUSY_TICK_MS` (see `Kconfig` next to this file).

Push a config and calibrate without the app:

```sh
python3 remappr-firmware/tools/control_cli/make_joystick_blob.py j.rmbc \
	--version 1 --axis 0:x:aggressive:8:5 --axis 1:y:linear:8:5:invert
python3 remappr-firmware/tools/control_cli/control_cli.py --pid 0x0004 push j.rmbc
python3 remappr-firmware/tools/control_cli/control_cli.py --pid 0x0004 joy-cal all begin
python3 remappr-firmware/tools/control_cli/control_cli.py --pid 0x0004 joy-cal all centre
python3 remappr-firmware/tools/control_cli/control_cli.py --pid 0x0004 joy-cal all finish
python3 remappr-firmware/tools/control_cli/control_cli.py --pid 0x0004 joy-state
```

## Status

Builds for `native_sim` (boot log only) and the nRF52840 DK, over USB or,
with the `remappr-radio-local` snippet, through the 2.4 GHz dongle, and as a cluster member; the model, the table and
the verbs are covered by the `joystick`, `config_blob` and `control` suites.
Not yet run on hardware: no stick has been wired. TBL_RADIO is not applied
yet (audit #29).
