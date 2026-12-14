<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# sim — cluster simulator node

**A test harness, not a product image.** Preset `sim` of
[`app/remappr`](../../README.md) (was `app/cluster_node`): a minimal node-bus
host used by the cluster simulator ([`tools/cluster_sim`](../../../../tools/cluster_sim))
to run multi-node scenarios on `native_sim` (nodes talk over PTYs), and a small
demo image for the RGB, haptic and OLED services.

Real clustered keyboards use the [`keyboard`](../keyboard/README.md) preset,
whose role (coordinator or follower) comes from the config. Here the role is
fixed at build time instead: `main_sim.conf` builds the main (`NODE_ID=0`), the
default build is a follower.

## Targets

`native_sim` is the simulator target (the node-bus ports are PTYs). The
bench rigs in `tests/rigs/sim/` map the node-bus ports and the demo LEDs,
haptics and display onto real boards for bring-up; a hardware build passes
one with `-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/sim/<board>.overlay`.

## Build

```sh
west build -p always -b native_sim --no-sysbuild remappr-firmware/app/remappr \
	-- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE=main_sim.conf
west build -p always -b <board> --sysbuild remappr-firmware/app/remappr \
	-- -DFILE_SUFFIX=sim -Dremappr_EXTRA_CONF_FILE="rgb_sim.conf;haptic_sim.conf;oled_sim.conf"
```

Config fragments: `main_sim.conf` (main role), `election_sim.conf`,
`config_sync_sim.conf` (the main seeds a small config blob to followers),
`rgb_sim.conf`, `haptic_sim.conf`, `oled_sim.conf`. Scenario commands are in
[`tools/cluster_sim/README.md`](../../../../tools/cluster_sim/README.md).
