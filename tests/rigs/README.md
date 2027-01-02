<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Bench rigs

How the bench is wired for tests: devicetree overlays and Kconfig fragments
for one bench setup on one board. A rig is a test input, never a product
input: nothing picks it up by board name. A build that wants a rig passes it
explicitly, the way the `app/remappr/sample.yaml` scenarios and
`app/remappr/CMakePresets.json` do:

```sh
west build -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc \
	-DREMAPPR_FLASHMAP=nrf52840dk \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/coproc/nrf52840dk.overlay
```

A relative path is taken from `app/remappr`. Under sysbuild the variables are
image-scoped (`-Dremappr_EXTRA_DTC_OVERLAY_FILE`, `-Dremappr_EXTRA_CONF_FILE`);
without sysbuild (native_sim, the IDE presets) they are plain
`EXTRA_DTC_OVERLAY_FILE` / `EXTRA_CONF_FILE`.

What a controller board *is* (status LEDs, safe-boot button, firmware-update
route, watchdog, USB limits) is not a rig either: a board-gen shield from the
boards catalog (west project `remappr_boards`) carries it, and the HID set
comes from `app/remappr/app_<preset>.overlay`. A scenario on a bare board (no
shield) takes the board's facts from the `keyboard` / `dongle` rigs below
until the catalog has a device for it (docs/boards-and-config-plan.md).

| Rig | Files | Used by |
| --- | --- | --- |
| `coproc` | `nrf52840dk.overlay`, `nrf54l15dk.overlay`: SPIS toward the main MCU, data-ready GPIO, status LEDs | preset `coproc` |
| `dongle` | `nrf52840dk.overlay` + `.conf`: the receiver on a DK (USB on J3, console on UART0, bench USB name); `nrf52840dongle.overlay`: the stick's LEDs and firmware-update route | preset `dongle` |
| `keyboard` | `nrf54lm20dk.overlay` (status LED, watchdog), `nucleo_u575zi_q.overlay` (no pointer interface for the endpoint budget, safe-boot, LED, fw-update route, watchdog): bare boards; `promicro_nrf52840.overlay` (uart0/pwm0 freed for the `nrf52840_test` wiring) | preset `keyboard` |
| `mouse` | `nrf52840dk.overlay`: HID set, DK buttons as mouse buttons, PAW3395 on the Arduino header, input layout; `nrf52840dk_safe_boot.overlay`: button 4 is also the safe-boot button; `nrf52840dk_ui.overlay`: a WS2812 chain on A2, a haptic actuator on LED 1 | preset `mouse` on the DK |
| `joystick` | `nrf52840dk.overlay`: HID set, thumbstick + d-pad on the Arduino header, DK buttons as A/B/X/Y, input layout | preset `joystick` on the DK |
| `inputs` | `nrf52840dk.overlay`: two encoders on D0/D1 and D7/A4, a slider on A5, on top of the `mouse` or `joystick` rig | presets `mouse` and `joystick` on the DK |
| `trackball` | `nrf52840dk.overlay`: the `mouse` rig's sensor and buttons next to the shield `remappr_proto_matrix_nrf52840dk`; `nucleo_u5a5zj_q.overlay`: a PAW3395 on the Arduino header and three buttons next to `remappr_bench14` | preset `keyboard` with `CONFIG_REMAPPR_NODE_MOUSE=y` |
| `gamepad` | `nucleo_u5a5zj_q.overlay`, `nrf52840dk.overlay`: a stick and buttons (on the Nucleo a d-pad too), and the gamepad's USB interface, on top of the `trackball` rig | preset `keyboard` with `CONFIG_REMAPPR_NODE_MOUSE=y` and `CONFIG_REMAPPR_NODE_JOYSTICK=y`; with the snippet `remappr-node-bus-main` the coordinator of gamepad members |
| `sim` | `nrf52840dk.overlay` (uart1 port, WS2812, OLED, haptic), `nucleo_u5a5zj_q.overlay`, `nucleo_u575zi_q.overlay` (usart2/usart3 ports) | preset `sim` on hardware |
| `node_bus` | `nrf52840dk_member.overlay` (uart1 upstream port, on top of the `mouse` or `joystick` rig); `nrf52840dk_main.overlay` (the same uart1 as a downstream port, on top of the `mouse` rig, with the snippet `remappr-node-bus-main`); `nucleo_u575zi_q_follower.overlay` + `.conf` (USER-button keymap, usart2 upstream, follower role) | cluster members on the bench, and a mouse as the coordinator |
| `peer` | `esb.overlay`, `ble.overlay` (the peer-link cluster port) | D6 ESB / BLE peer pairs |

The sim preset on `native_sim` (PTY ports) and the empty `native_sim_keyboard`
overlay stay in `app/remappr/boards/`: they are the test platform itself, no
product is built on `native_sim`, and `tools/cluster_sim` builds on them as is.
The Nucleo-only snippets (`snippets/remappr-*/boards/`) are rigs too, but a
snippet is already opt-in, so they stay with their snippet.
