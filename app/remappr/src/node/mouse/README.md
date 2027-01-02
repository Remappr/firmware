<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# mouse

A standalone mouse. Zephyr input events (relative motion, buttons, wheel) are
coalesced by `lib/mouse` into one report per input sync and sent over USB, over
the 2.4 GHz dongle with a radio build, or over BLE with the `remappr-ble`
snippet. Like every image it routes through the host-link arbiter (USB first,
then the dongle, then BLE). Over BLE it sends at most one report per connection
interval (133 Hz) and adds up the motion in between.

The same code is the trackball of a keyboard
([how the two share a node](../../../README.md#a-keyboard-with-a-trackball)); the rest
of this page is about the mouse.

It is configured by a pushed config (a `remappr.device` document with
`personality: "mouse"`, compiled to `TBL_PERSONALITY` + `TBL_MOUSE` +
`TBL_RADIO`): DPI, the acceleration curve, axis inverts and swap, the scroll
divisor, the button map, and the 2.4 GHz link settings. Raw sensor samples go
through that transform (`lib/mouse`) before they are reported. The app reaches
it over the vendor-HID control interface on USB, or through the dongle relay;
the MOUSE verbs (`GET_MOTION_CONFIG`, `SET_DPI`, `SET_ACCEL_PROFILE`,
`SET_SCROLL_MODE`) are live tweaks that stand until a different config becomes
active. A config for another device is refused. `GET_DIAGNOSTICS` and
`GET_ERROR_COUNTERS` (`control_cli.py err-counters`) report its state; the
error counters include what became of each request the dongle relayed to it
and of each reply, so a relay that stops answering can be read over USB. It enumerates as "Remappr
Mouse" (1209:0003) and pairs with the dongle as a mouse.

## Behaviors on the buttons

With the default `Standard` preset (`REMAPPR_NODE_ENGINE_PRESET`, see
[`../engine/README.md`](../engine/README.md)) a config may carry a keymap for
the buttons: layers, keys and modifiers, media keys, tap-hold and stored
macros run through the behavior engine. A button keeps its button map when the
config has no keymap, when its cell is transparent down to the base layer, or
when no layer binds it; `&block` disables it. A direct action
(`TBL_ACTION_BINDING`) wins over the keymap. Keys, media keys and system
control need a route to a host: the keyboard interfaces in the board's
devicetree (`hid_kbd`, `hid_consumer`, `hid_sysctrl`), the 2.4 GHz dongle or a
cluster coordinator; without one GET_BEHAVIORS reports the output missing and
a config that uses it is refused. `Minimal` builds the engine out (0.1.0
behavior).

## Wheels, encoders and sliders

Every `gpio-qdec` in the devicetree is a wheel by default: it scrolls on its
`zephyr,axis` (`INPUT_REL_WHEEL`, or `INPUT_REL_HWHEEL` for sideways) with the
config's scroll settings. A keymap may bind any of them, per layer; on that layer the
binding runs instead of the scroll (rules: [`../engine/README.md`](../engine/README.md)).
A `remappr,slider` may be bound the same way, else it does its devicetree `function`.

## Lights and haptics

With `CONFIG_REMAPPR_RGB_LED` and an LED device the mouse shows the lights of its
config (`TBL_LIGHTING`, `TBL_RGB`: LED n takes the color of button n) at boot and
on a push, or a dim rainbow without any; `&light` keys and lighting actions change
them. With `CONFIG_REMAPPR_HAPTIC_SVC` a button may play a haptic effect
(`&haptic`). In recovery the stored lights do not run.

## A keyboard that types through the mouse

Built with the snippet `remappr-node-bus-main` and a downstream `remappr,node-bus-port`
in the devicetree (on the nRF52840 DK `tests/rigs/node_bus/nrf52840dk_main.overlay`),
the mouse is the coordinator of a wired cluster: the keys, modifiers, media and system
keys of a keyboard on that port go to the mouse's host, merged with the keys on the
mouse's own buttons. It needs the `hid_kbd` interface and the behavior engine; without
them the build stops. The role is fixed in the build, not in a config.

What does not work: the keyboard's mouse keys and its trackball do nothing while it is
joined to a mouse, a second mouse or a joystick on the port runs alone on its own host
link, and the mouse gives its members no config.

## Safe mode

On a board with a `safe-boot` button (devicetree alias) the mouse has
[safe mode](../../../../../docs/standards/safe-mode-and-config-slots.md): after
three boots in a row that did not last 8 s, or with the button held at power-on,
it ignores its stored config, runs its built-in settings and waits for a new
config over USB.

## Hardware

Any Zephyr board with a USB device controller and a pointer input that reports
Zephyr input events (a sensor driver, or buttons for testing), described in the
devicetree overlay (on the nRF52840 DK the bench rig
`tests/rigs/mouse/nrf52840dk.overlay`, passed with
`-Dremappr_EXTRA_DTC_OVERLAY_FILE`). The overlay also declares:

- `hid_ctrl`, the control interface;
- a `remappr,mouse` node: the sensor's own resolution (`native-cpi`) and the
  DPI range a config may pick; motion is scaled in software;
- the `config_a` / `config_b` partitions, in the build's memory map
  (`-DREMAPPR_FLASHMAP`; `nrf52840dk` on the DK).

On the nRF52840 DK the four buttons are left, right, middle and back.
The `remappr-radio-local` snippet adds an on-chip 2.4 GHz radio. Where it has been built:
[tested microcontrollers](../../../../README.md#tested-microcontrollers).

## Build

```sh
west build -p always -b <board> --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=mouse \
	-DREMAPPR_FLASHMAP=<memory map overlay> [-Dremappr_SNIPPET=remappr-radio-local]
```

The `remappr-radio-local` snippet adds the in-process 2.4 GHz radio (ESB) and its crypto. App
options: `REMAPPR_MOUSE_EVENT_QUEUE_DEPTH` (see `Kconfig` next to this file). Bench fixtures (a shell to inject motion on a board with no
sensor): [`tests/hil/mouse`](../../../../tests/hil/mouse).

Push a config without the app:

```sh
python3 remappr-firmware/tools/control_cli/make_mouse_blob.py m.rmbc \
	--version 2 --cpi 1600 --invert-wheel --button-map 1,0,2,3,4,5,6,7
python3 remappr-firmware/tools/control_cli/control_cli.py --pid 0x0003 push m.rmbc
python3 remappr-firmware/tools/control_cli/control_cli.py push --short-id N m.rmbc  # via the dongle
```

## Status

Proven on an nRF52840 DK (2026-10-13), over USB and over the 2.4 GHz radio:
configs pushed directly and through the dongle, the motion settings and button
map checked with motion injected from the input shell, live DPI kept across a
reboot. Since then it runs a real PAW3395 sensor through our own driver
(`drivers/input/paw3395/remappr_paw3395.c`, measured on a printed base), with its
settings in the PART namespace and battery reporting.
