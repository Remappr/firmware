<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# remappr

One app for every Remappr image ([universal device model](../../docs/plans/universal-device-model.md) §3).
A **preset** picks the image: pass `-DFILE_SUFFIX=<preset>` and Zephyr takes
`prj_<preset>.conf`, `boards/<board>_<preset>.overlay` / `.conf` and
`sysbuild_<preset>.conf` instead of the unsuffixed files. The preset's conf sets
`CONFIG_REMAPPR_IMAGE_<...>`, which picks the image's sources (`src/<image>/`)
and options. Sysbuild names the image `remappr`, so image-scoped arguments are
`-Dremappr_<VAR>` (for example `-Dremappr_EXTRA_CONF_FILE=...`).

| Preset | Image | Sources | Notes |
| --- | --- | --- | --- |
| `coproc` | [radio coprocessor](src/coproc/README.md) | `src/coproc/` | |
| `dongle` | [2.4 GHz dongle](src/dongle/README.md) | `src/dongle/` | |
| `mouse` | [mouse](src/node/mouse/README.md) | `src/node/mouse/` | 2.4 GHz: `-Dremappr_SNIPPET=remappr-radio-local` |
| `joystick` | [joystick](src/node/joystick/README.md) | `src/node/joystick/` | 2.4 GHz: `-Dremappr_SNIPPET=remappr-radio-local` |
| `keyboard` | [keyboard](src/node/keyboard/README.md) | `src/node/keyboard/` | 2.4 GHz: snippet `remappr-radio-local`; election: `election_keyboard.conf` |
| `sim` | [cluster simulator node](src/sim/README.md) | `src/sim/` | test harness for `tools/cluster_sim`; role fragments `main_sim.conf`, `election_sim.conf`, `config_sync_sim.conf`, `fn_report_sim.conf`; demo services `rgb_sim.conf`, `haptic_sim.conf`, `oled_sim.conf` |

The keyboard, mouse and joystick are functions of one node runtime,
`src/node/`. Its `main.c` is the only `main()` of these images: it boots through
`remappr_boot_run()` and runs the one loop. A function is an entry of a link-time
list (`REMAPPR_NODE_FN_DEFINE`, `src/node/node.h`): its boot steps, where a key or
an encoder detent goes, and its part of each loop pass. Each preset builds one
function (`CONFIG_REMAPPR_IMAGE_NODE` plus `CONFIG_REMAPPR_NODE_KEYBOARD`, `_MOUSE`
or `_JOYSTICK`); a build may add another. A node with no function, or with a set
that does not work together yet, stops at configure time.

A pass of the loop, in order: sleep until there is work, take the queued input,
poll the sliders, run the engine, send the reports still owed, retry a cluster
member's forwards, the function's own tick, serve the control plane, then follow
what a request changed (lights, settings, screen). What differs between the
functions, and is kept:

- The keyboard queues a whole burst of edges and the engine replays them by their
  capture times. A mouse or joystick runs the engine at each edge.
- The keyboard polls its sliders last, after the control plane.
- A mouse sends at the sync of an input report, paced to its report rate. A
  joystick sends once a pass, when the queue is empty.
- A keyboard re-sends its held keys as soon as the cluster uplink comes or goes, and a
  joystick or a keyboard's gamepad its whole state; a mouse with its next report.

### A keyboard with a trackball

The keyboard preset plus the pointer function, on a board whose devicetree has the
sensor and its buttons:

```sh
west build -p always -b nucleo_u5a5zj_q --sysbuild remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=keyboard -Dremappr_CONFIG_REMAPPR_NODE_MOUSE=y \
	-Dremappr_SHIELD=remappr_bench14 -DREMAPPR_FLASHMAP=nucleo_u5a5zj_q \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/trackball/nucleo_u5a5zj_q.overlay
```

It is one node, not two in one box:

- **Identity.** Its personality, USB name, image class and radio type are the
  keyboard's; its function bits show the pointer too.
- **Positions.** One numbering: the matrix keys and the keymap's `extra-input-codes`,
  then the eight buttons of a mouse (left, right, middle, back, forward, side, extra,
  task, whichever the board has), then the `remappr,extra-input` nodes. The first
  group keeps the numbers it has without a trackball, and so does a node with one
  function. In `remappr,input-layout` a trackball button names its key with `press`.
- **Buttons.** Each position runs its direct action, else what the keymap binds, else
  its native control: a trackball button is its mouse button (through the config's
  button map), a key has none.
- **Config.** One stored config with a keymap, and with the pointer's `TBL_MOUSE`;
  both are checked before it is taken. The MOUSE verbs work as on a mouse.
- **Pointer.** The ball, the native buttons, mouse keys and a cluster's members go
  into one report, at the set report rate. A button is up when its last holder lets go.
  `TBL_MOUSE`'s acceleration curve applies to the ball by its speed and to mouse keys
  by how long they are held.
- **Encoders.** One no binding takes scrolls.

### Gamepad controls on a keyboard

`-Dremappr_CONFIG_REMAPPR_NODE_JOYSTICK=y` adds the gamepad function to a keyboard, with
or without a trackball, on a board whose devicetree has its USB interface
(`remappr/gamepad-hid.dtsi`; rigs: `tests/rigs/gamepad/`). The rules are the trackball's,
and:

- **Positions.** The gamepad's buttons are the `gpio-keys` children with a gamepad or
  d-pad code (`INPUT_BTN_SOUTH` to `_THUMBR`, `INPUT_BTN_DPAD_*`), in devicetree order.
  They come last, so adding them moves no other position. Any other key's code stays a
  key.
- **Buttons.** A gamepad button's native control is its gamepad button or hat direction.
  Any key may be bound to a gamepad button, a hat direction or an axis with a direct
  action (`TBL_ACTION_BINDING`), so a keyboard with no gamepad hardware can be one too.
- **Config.** `TBL_JOYSTICK` next to the keymap, version 2 only: a version 1 table, which
  still carried the shaping, is refused. The JOYSTICK verbs work as on a joystick.
- **Links.** The gamepad report goes over USB, the 2.4 GHz dongle and the wire to a cluster
  coordinator that has a gamepad interface; under one without, the gamepad does nothing
  while the keys go through. It has no BLE form yet, and no form on a radio link between
  two halves.
- **Endpoints.** The full set needs seven USB IN endpoints: an nRF52840 has exactly
  seven, an STM32U575 five.

A pointer and a gamepad without a keyboard do not share a node yet: a configure error.

```sh
west build -p always -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc \
	-DREMAPPR_FLASHMAP=nrf52840dk \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/coproc/nrf52840dk.overlay
```

## Building a catalog device

A product is a device JSON from the `Remappr/boards` catalog (or your own
source). The firmware tree names no board: board-gen turns the JSON into a
bundle (`boards/shields/<slug>[_<node>]/` + `<slug>.build.json` + the memory
map), and one script builds every image in it, passing the bundle as
`-DBOARD_ROOT`:

```sh
python3 remappr-firmware/tools/recipe/build_from_json.py <bundle or build.json> --out builds/<name> --run
```

A checkout that carries the catalog as the `remappr_boards` west module can also
build a catalog device by hand: the shield comes from the module and the memory
map is named as `<controller>[:<map>]`, resolved under
`controllers/*/<controller>/flashmap/<map>.overlay` (exactly one match, else the
build fails):

```sh
west build -p always -b nucleo_u5a5zj_q --sysbuild remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=keyboard -DSHIELD=remappr_bench14 \
	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q
west build ... -DREMAPPR_FLASHMAP=nrf52840dk:store   # a named, non-default map
```

`boards/<board>_<preset>.*` here holds controller facts only. Bench-rig wiring
(node-bus USART, coproc SPIS, sim overlays) lives in `tests/rigs/` and the
twister scenarios pass it explicitly.

## Bootloader and memory map

Every hardware image gets MCUboot by default (`SB_CONFIG_REMAPPR_MCUBOOT`; the
sim preset has none), with the options and their defaults in
`Kconfig.sysbuild`. Nothing here names a board: a build supplies the memory
map as config.

- `-DREMAPPR_FLASHMAP=<overlay>` (a path, or `<controller>[:<map>]` from the
  `remappr_boards` module, see above) is one devicetree overlay with the partitions
  (`boot_partition`, `slot0_partition`, `slot1_partition`, `config_a_partition`,
  `config_b_partition`, `storage_partition`) and any RAM block both images must
  agree on. Sysbuild applies it to the app and to MCUboot. Without it the build
  takes the board's own map, which must then have those partitions.
- `-DSB_CONFIG_REMAPPR_MCUBOOT=n` builds the app alone, for a board whose
  vendor bootloader must stay first or a bench build that needs none.
- `-DSB_CONFIG_REMAPPR_MCUBOOT_DFU_USB=y` gives MCUboot its own USB DFU mode
  (default: none): holding the board's `mcuboot-button0` at reset, or no
  bootable image, puts MCUboot in DFU as `1209:0005` "Remappr Bootloader", and
  the app reports the `usb-dfu` route. For chips with no ROM USB bootloader
  and no vendor bootloader claiming the same button; it costs MCUboot about
  25 KB. On Linux, dfu-util needs the udev rules in `tools/udev/`.
- A product JSON sets both: `sysbuild` options and the map file (`tools/recipe`).

The maps belong to the controllers in the boards repo; a board-gen bundle
carries its own copy. The twister scenarios in `sample.yaml` pass them by name.

Every file in `boards/` carries a preset suffix: an unsuffixed board file would
be picked by every preset that has none of its own. `boards/` holds only what a
controller board is (HID set, status LEDs, safe-boot button, update route,
watchdog, USB limits), because Zephyr applies it to every build on that board.
How the bench is wired (coprocessor SPI, node-bus ports, sensors on a DK, the
sim preset on hardware) is a test rig in [`tests/rigs/`](../../tests/rigs/README.md),
passed explicitly by the scenarios that need it.
