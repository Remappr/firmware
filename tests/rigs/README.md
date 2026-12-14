<!-- SPDX-License-Identifier: Apache-2.0 -->
# Bench rigs

How the bench is wired for tests: devicetree overlays and Kconfig fragments
for one bench setup on one board. A rig is a test input, never a product
input: nothing picks it up by board name. A build that wants a rig passes it
explicitly, the way the `app/remappr/sample.yaml` scenarios and
`app/remappr/CMakePresets.json` do:

```sh
west build -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc \
	-DREMAPPR_FLASHMAP=boards/flashmap/nrf52840dk.overlay \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/coproc/nrf52840dk.overlay
```

A relative path is taken from `app/remappr`. Under sysbuild the variables are
image-scoped (`-Dremappr_EXTRA_DTC_OVERLAY_FILE`, `-Dremappr_EXTRA_CONF_FILE`);
without sysbuild (native_sim, the IDE presets) they are plain
`EXTRA_DTC_OVERLAY_FILE` / `EXTRA_CONF_FILE`.

What a controller board *is* (its HID set, status LEDs, safe-boot button,
firmware-update route, watchdog, USB limits) is not a rig: it stays in
`app/remappr/boards/<board>_<preset>.overlay` / `.conf` until the boards
catalog generates it (docs/boards-and-config-plan.md).

| Rig | Files | Used by |
| --- | --- | --- |
| `coproc` | `nrf52840dk.overlay`, `nrf54l15dk.overlay`: SPIS toward the main MCU, data-ready GPIO, status LEDs | preset `coproc` |
| `dongle` | `nrf52840dk.overlay` + `.conf`: the receiver on a DK (USB on J3, console on UART0, bench USB name) | preset `dongle` on the DK |
| `mouse` | `nrf52840dk.overlay`: HID set, DK buttons as mouse buttons, PAW3395 on the Arduino header, input layout | preset `mouse` on the DK |
| `joystick` | `nrf52840dk.overlay`: HID set, thumbstick + d-pad on the Arduino header, DK buttons as A/B/X/Y, input layout | preset `joystick` on the DK |
| `sim` | `nrf52840dk.overlay` (uart1 port, WS2812, OLED, haptic), `nucleo_u5a5zj_q.overlay`, `nucleo_u575zi_q.overlay` (usart2/usart3 ports) | preset `sim` on hardware |
| `node_bus` | `nrf52840dk_member.overlay` (uart1 upstream port); `nucleo_u575zi_q_follower.overlay` + `.conf` (USER-button keymap, usart2 upstream, follower role) | cluster members on the bench |
| `peer` | `esb.overlay`, `ble.overlay` (the peer-link cluster port), `control.overlay` (control HID on a DK keyboard) | D6 ESB / BLE peer pairs |

The sim preset on `native_sim` (PTY ports) and the empty `native_sim_keyboard`
overlay stay in `app/remappr/boards/`: they are the test platform itself, no
product is built on `native_sim`, and `tools/cluster_sim` builds on them as is.
The Nucleo-only snippets (`snippets/remappr-*/boards/`) are rigs too, but a
snippet is already opt-in, so they stay with their snippet.
