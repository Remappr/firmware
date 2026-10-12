<!-- SPDX-License-Identifier: Apache-2.0 -->
# cluster_node

**A test harness, not a product image.** A minimal node-bus host used by the
cluster simulator ([`tools/cluster_sim`](../../tools/cluster_sim)) to run
multi-node scenarios on `native_sim` (nodes talk over PTYs), and as a small
demo image for the RGB, haptic and OLED services.

Real clustered keyboards use [`keyboard_node`](../keyboard_node), whose role
(coordinator or follower) comes from the config. Here the role is fixed at build
time instead: `main.conf` builds the main (`NODE_ID=0`), the default build is a
follower.

## Targets

`native_sim` is the simulator target (the node-bus ports are PTYs). The overlays
in `boards/` map the node-bus ports and the demo LEDs, haptics and display onto
real boards for bring-up.

## Build

```sh
west build -p always -b native_sim remappr-firmware/app/cluster_node \
	-- -DEXTRA_CONF_FILE=main.conf
west build -p always -b <board> remappr-firmware/app/cluster_node \
	-- -DEXTRA_CONF_FILE="rgb.conf;haptic.conf;oled.conf"
```

Config fragments: `main.conf` (main role), `election.conf`, `config_sync.conf`
(the main seeds a small config blob to followers), `rgb.conf`, `haptic.conf`,
`oled.conf`. Scenario commands are in
[`tools/cluster_sim/README.md`](../../tools/cluster_sim/README.md).
