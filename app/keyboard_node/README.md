<!-- SPDX-License-Identifier: Apache-2.0 -->
# keyboard_node

The main Remappr device image. It scans a key matrix (and encoders), runs the
behavior engine, and sends HID reports to the best available host link: USB,
then the 2.4 GHz dongle, then BLE. The same image is also the node-bus
**coordinator** or **follower** of a clustered keyboard, chosen at runtime by
the config and the link negotiation.

It is the only app that reads the runtime config blob today: the keymap,
behaviors, combos, macros, RGB, encoders, cluster map, link profile and
autocorrect all come from the stored RMBC blob (`src/kb_config.c`). Without a
stored blob it falls back to the devicetree `remappr,keymap` defaults.

## Boards

| Board | Notes |
| --- | --- |
| `nucleo_u5a5zj_q` | STM32U5A5. Main MCU of the split tier (radio on a coprocessor over SPI). MCUboot. |
| `nucleo_u575zi_q` | STM32U575. Node-bus follower on the bench. MCUboot. No mouse interface (out of USB endpoints). |
| `nrf52840dk/nrf52840` | Single-chip 2.4 GHz node (`radio_local.conf`) or matrix test board. No MCUboot. |
| `promicro_nrf52840/nrf52840/uf2` | UF2 build for the `nrf52840_test` macropad. |
| `nrf54lm20dk/nrf54lm20a/cpuapp` | Builds in CI (MCUboot, frozen flash map); not run on hardware. |
| `native_sim` | Boot smoke test only. |

Hardware comes from a shield, scoped to this image so it does not leak into
MCUboot: `-Dkeyboard_node_SHIELD=<shield>` with `remappr_bench14`,
`remappr_proto_matrix` or `nrf52840_test` (see [`boards/shields/`](../../boards/shields)).

Transports and roles are added with [snippets](../../snippets):
`remappr-radio-spi` (2.4 GHz through a coprocessor), `remappr-ble`,
`remappr-node-bus-main`, `remappr-failover-degrade`, `remappr-failover-election`,
`remappr-hid-mouse`, `remappr-onboard-btn`.

## Build

```sh
# STM32U5A5 + bench shield + 2.4 GHz through the coprocessor
west build -p always -b nucleo_u5a5zj_q remappr-firmware/app/keyboard_node \
	-S remappr-radio-spi -- -Dkeyboard_node_SHIELD=remappr_bench14

# nRF52840 DK as a single-chip 2.4 GHz node
west build -p always -b nrf52840dk/nrf52840 remappr-firmware/app/keyboard_node \
	-- -Dkeyboard_node_SHIELD=remappr_proto_matrix -Dkeyboard_node_EXTRA_CONF_FILE=radio_local.conf
```

MCUboot boards build through sysbuild: flash `mcuboot` once, then
`keyboard_node/zephyr/zephyr.signed.hex`. CLion presets are in
`CMakePresets.json` (app image only, no MCUboot).

Extra config files in this directory:

- `radio_local.conf` — in-process 2.4 GHz radio (ESB) with the config store and
  control plane, so the node answers relayed reads.
- `election.conf` — node-bus main election (opt-in).
- `dk_buttons.overlay` — the nRF52840 DK's four buttons as a test keymap.

## Configure and control

Push a config with the Remappr app, or with
[`tools/control_cli`](../../tools/control_cli) (`push`, `info`, `diag`,
`cluster-diag`, …). The control interface is a vendor HID interface on USB, a
GATT service with `remappr-ble`, or relayed through the dongle with a radio
build. The plain nRF52840 DK build has no control interface.

## Bench-only files

`bench/` holds overlays and config fragments for bench bring-up (tier tests,
RGB/WS2812, ADC fader, system-control and unicode shells, an onboard button).
`src/kb_bench.c` stays inert unless a bench overlay enables it. None of these
are used by a product build.

## Status

Proven on the U5A5 and U575 Nucleo boards (standalone, split tier with the
coprocessor and dongle, and as a node-bus coordinator/follower pair) and on the
nRF52840 DK. Bench results and open checks:
[`docs/hil/2026-10-audit-verification.md`](../../docs/hil/2026-10-audit-verification.md).
Control-plane authentication is built but off on every board (`CONTROL_AUTH=n`,
marked DEV) and not yet proven on hardware.
