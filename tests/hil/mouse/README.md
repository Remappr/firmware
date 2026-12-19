<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# mouse bench fixtures

Configuration fragments for hardware-in-the-loop checks of
the `mouse` preset of [`app/remappr`](../../../app/remappr/src/node/mouse/README.md). Test assets, not part of a product build.

- `shell.conf` — a console shell with Zephyr's `input` commands, so motion and
  wheel can be injected on a board with no sensor (the nRF52840 DK). Its four
  buttons are already mouse buttons in the bench rig
  (`tests/rigs/mouse/nrf52840dk.overlay`).

```sh
HIL=$PWD/remappr-firmware/tests/hil/mouse
west build -b nrf52840dk/nrf52840 remappr-firmware/app/remappr -- -DFILE_SUFFIX=mouse \
	-Dremappr_SNIPPET=remappr-radio-local -Dremappr_EXTRA_CONF_FILE=$HIL/shell.conf \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/mouse/nrf52840dk.overlay
```

Inject on the console (`input report <type> <code> <value> [sync]`, type 2 =
relative axis):

```
input report 2 0 40 0
input report 2 1 -10 1
```

## PAW3395 sensor

With a `pixart,paw3395` node in the board overlay (the DK's, on the Arduino
header), `shell.conf` also brings the `paw3395` commands
(`CONFIG_REMAPPR_PAW3395_SHELL`) over every setting and procedure of the
datasheet ([plan §7](../../../docs/plans/paw3395-driver-plan.md)):

```
paw3395 info                    IDs, state, settings in force
paw3395 stats                   a fresh read: SQUAL, RawData, shutter; counters
paw3395 observe                 Chip_Observation health check (0xB7 / 0xBF)
paw3395 frame                   36x36 RawData frame as hex rows (hold still)
paw3395 cpi 1600 [3200]         resolution, X [and Y]
paw3395 mode hp|lp|office|corded
paw3395 lift 1|2|cal            lift cut-off; cal after a passed liftcal
paw3395 liftcal start|stop|aid|status
paw3395 snap on|off             angle snap
paw3395 tune -10                angle tune, degrees
paw3395 axis off off on         swap, invert-x, invert-y
paw3395 awake on|off            rest modes off / on
paw3395 rest [6 x ms]           rest timings; none prints them
paw3395 shutdown | wake
paw3395 reg 0x0c4e [0x0a]       a register; 0xBBRR for bank BB
```

SQUAL and RawData mean most in run mode: `paw3395 awake on` first, with the
sensor resting flat on the surface. For a periodic log of the same readings,
add `-DCONFIG_REMAPPR_PAW3395_DIAG_MS=500` to the build.

If the DK's console drops characters (a `frame` dump with short rows), turn
off the J-Link's mass-storage drive ([plan §6](../../../docs/plans/paw3395-driver-plan.md)).
Measure lift-off while sliding, not resting: the lift bit holds its state
near the cut-off.

The same settings, procedures and readings through the generic SENSOR verbs
(docs/plans/sensor-settings-plan.md) are `control_cli.py sensors`, `sensor-set`,
`sensor-cal` and `sensor-metrics`. `sensor_defaults.overlay` adds product
defaults through `remappr,setting-defaults`, as a board built from a JSON
config gets them:

```sh
west build -b nrf52840dk/nrf52840 remappr-firmware/app/remappr -- -DFILE_SUFFIX=mouse \
	-Dremappr_EXTRA_CONF_FILE="$HIL/shell.conf" \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE="../../tests/rigs/mouse/nrf52840dk.overlay;$HIL/sensor_defaults.overlay"
```
