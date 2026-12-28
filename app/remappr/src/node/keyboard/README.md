<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Keyboard (preset `keyboard`)

The main Remappr device image. It scans a key matrix (and encoders), runs the
behavior engine, and sends HID reports to the best available host link: USB,
then the 2.4 GHz dongle, then BLE. The same image is also the node-bus
**coordinator** or **follower** of a clustered keyboard, chosen at runtime by
the config and the link negotiation. What its members send is merged in
`subsys/remappr/cluster/cluster_coord.c`; members that send positions get their place
in the keymap from `cluster_place.c` beside it.

The keymap, behaviors, combos, macros, RGB, encoders, cluster map, link
profile, 2.4 GHz radio settings and autocorrect all come from the stored RMBC
blob (`src/kb_config.c`). On a split build the radio settings go on to the
radio coprocessor over SPI. Without a stored blob it falls back to the
devicetree `remappr,keymap` defaults.

## Hardware

Any Zephyr board with a USB device controller and GPIOs for the keys. What the
device has is described in devicetree, not in this app's code:

- **Keys and LEDs** come from a shield (board-gen, the boards catalog), applied to this
  image only so they do not leak into MCUboot: `-Dremappr_SHIELD=<shield>`.
  The matrix driver (`remappr,kbd-matrix`) takes rows, columns and diode
  direction from devicetree.
- **Board files** in `boards/` add what a board needs beyond the shield: which
  subsystems it enables, the control interface, flash partitions for MCUboot.
  A new board adds a `<board>.conf` and `<board>.overlay` here.
- **Transports and roles** are added with [snippets](../../../../snippets):
  `remappr-radio-spi` (2.4 GHz through a radio coprocessor), `remappr-ble`,
  `remappr-node-bus-main`, `remappr-failover-degrade`,
  `remappr-failover-election`, `remappr-hid-mouse`, `remappr-onboard-btn`.
  `remappr-radio-local` enables an on-chip 2.4 GHz radio instead;
  `remappr-esb-peer` / `remappr-ble-peer` link two halves over ESB / BLE.

With `CONFIG_REMAPPR_NODE_MOUSE=y` and a motion sensor the keyboard has a trackball
([how the two share a node](../../../README.md#a-keyboard-with-a-trackball)); with
`CONFIG_REMAPPR_NODE_JOYSTICK=y` it has
[gamepad controls](../../../README.md#gamepad-controls-on-a-keyboard).

Where it has run: [tested microcontrollers](../../../../README.md#tested-microcontrollers).

## Build

```sh
# A board with a shield
west build -p always -b <board> remappr-firmware/app/remappr \
	-- -DFILE_SUFFIX=keyboard -Dremappr_SHIELD=<shield>

# The same, with 2.4 GHz through a radio coprocessor
west build -p always -b <board> remappr-firmware/app/remappr \
	-S remappr-radio-spi -- -DFILE_SUFFIX=keyboard -Dremappr_SHIELD=<shield>

# The same, with an on-chip 2.4 GHz radio
west build -p always -b <board> remappr-firmware/app/remappr \
	-- -DFILE_SUFFIX=keyboard -Dremappr_SHIELD=<shield> -Dremappr_SNIPPET=remappr-radio-local
```

Boards with an MCUboot flash map (see `app/remappr/sysbuild/`) build through sysbuild:
flash `mcuboot` once, then `remappr/zephyr/zephyr.signed.hex`. CLion
presets are in `CMakePresets.json` (app image only, no MCUboot).

Extra config file in `app/remappr`:

- `election_keyboard.conf` — node-bus main election (opt-in).

## Configure and control

Push a config with the Remappr app, or with
[`tools/control_cli`](../../../../tools/control_cli) (`push`, `info`, `diag`,
`cluster-diag`, …). The control interface is a vendor HID interface on USB, a
GATT service with `remappr-ble`, or relayed through the dongle with a radio
build. A board that enables none of these has no control interface.

## Bench fixtures

The image has no bench-only code. Bench rigs are described with the same
devicetree nodes a product board uses (`remappr,extra-input` keys,
`remappr,slider` sliders, `remappr,status-led` LEDs), and their overlays and
config fragments live in
[`tests/hil/keyboard_node`](../../../../tests/hil/keyboard_node).

## Status

Proven on hardware: standalone, split (with a radio coprocessor and the
dongle), and as a coordinator/follower pair on the node bus. Bench results and
open checks are in
[`docs/hil/2026-10-audit-verification.md`](../../../../docs/hil/2026-10-audit-verification.md).
Control-plane authentication is built but off on every board (`CONTROL_AUTH=n`,
marked DEV) and not yet proven on hardware.
