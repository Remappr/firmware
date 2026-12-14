<!-- SPDX-License-Identifier: Apache-2.0 -->
# remappr

One app for every Remappr image ([universal device model](../../docs/universal-device-model.md) §3).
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
| `mouse` | [mouse](src/node/mouse/README.md) | `src/node/mouse/` | 2.4 GHz: `-Dremappr_EXTRA_CONF_FILE=radio_local_mouse.conf` |
| `joystick` | [joystick](src/node/joystick/README.md) | `src/node/joystick/` | 2.4 GHz: `-Dremappr_EXTRA_CONF_FILE=radio_local_joystick.conf` |
| `keyboard` | [keyboard](src/node/keyboard/README.md) | `src/node/keyboard/` | 2.4 GHz: `radio_local_keyboard.conf`; election: `election_keyboard.conf` |
| `sim` | [cluster simulator node](src/sim/README.md) | `src/sim/` | test harness for `tools/cluster_sim`; role fragments `main_sim.conf`, `election_sim.conf`, `config_sync_sim.conf`; demo services `rgb_sim.conf`, `haptic_sim.conf`, `oled_sim.conf` |

The keyboard, mouse and joystick are functions of one node runtime,
`src/node/`. Its `main.c` is the only `main()` of these images: it boots the
function through `remappr_boot_run()` and runs its loop. Each preset picks one
function (`CONFIG_REMAPPR_IMAGE_NODE` plus `CONFIG_REMAPPR_NODE_KEYBOARD`,
`_MOUSE` or `_JOYSTICK`), whose `node_function` (`src/node/node.h`) supplies the
boot steps and one loop step.

```sh
west build -p always -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc \
	-DREMAPPR_FLASHMAP=boards/flashmap/nrf52840dk.overlay \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/coproc/nrf52840dk.overlay
```

## Bootloader and memory map

Every hardware image gets MCUboot by default (`SB_CONFIG_REMAPPR_MCUBOOT`; the
sim preset has none), with the options and their defaults in
`Kconfig.sysbuild`. Nothing here names a board: a build supplies the memory
map as config.

- `-DREMAPPR_FLASHMAP=<overlay>` is one devicetree overlay with the partitions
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
  25 KB. On Linux, dfu-util needs a udev rule giving the user `1209:0005`.
- A product JSON sets both: `sysbuild` options and the map file (`tools/recipe`).

`boards/flashmap/` holds the maps of the bench boards; the twister scenarios in
`sample.yaml` pass them.

Every file in `boards/` carries a preset suffix: an unsuffixed board file would
be picked by every preset that has none of its own. `boards/` holds only what a
controller board is (HID set, status LEDs, safe-boot button, update route,
watchdog, USB limits), because Zephyr applies it to every build on that board.
How the bench is wired (coprocessor SPI, node-bus ports, sensors on a DK, the
sim preset on hardware) is a test rig in [`tests/rigs/`](../../tests/rigs/README.md),
passed explicitly by the scenarios that need it.
