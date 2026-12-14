<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# keyboard_node bench fixtures

Configuration fragments and devicetree overlays for hardware-in-the-loop checks
of the `keyboard` preset of [`app/remappr`](../../../app/remappr/src/node/keyboard/README.md). They are test assets, not
part of any product build: each one only adds devicetree nodes or Kconfig
options on top of a normal build. Nothing in the firmware knows about them;
everything they use is a generic feature:

- extra keys are `remappr,extra-input` nodes (positions after the keymap's),
- encoders are ordinary `gpio-qdec` nodes, bound by a pushed config,
- sliders are `remappr,slider` nodes,
- status LEDs are `remappr,status-led` nodes,
- input logging is Zephyr's `CONFIG_INPUT_EVENT_DUMP`.

Point the build at this directory and pass the fragments to the app image:

```sh
HIL=$PWD/remappr-firmware/tests/hil/keyboard_node
west build -b <board> remappr-firmware/app/remappr -- -DFILE_SUFFIX=keyboard \
	-Dremappr_EXTRA_CONF_FILE="$HIL/<fragment>.conf" \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE="$HIL/<overlay>.overlay"
```

The whole Nucleo-U5A5ZJ-Q rig (bench14 matrix and strip, node-bus main, radio
coprocessor, onboard button, fader, OLED + EC11 module) builds and flashes with one
command, [`../rig_nucleo_u5a5zj_q.sh`](../rig_nucleo_u5a5zj_q.sh) (`all --coproc`
also flashes the nRF52840 DK coprocessor).

An overlay's file name ends in the board it is written for. On a build that
also uses a shield, an extra overlay passed this way can stop the shield from
being found; wrap that fixture in a snippet instead, as
[`remappr-onboard-btn`](../../../snippets/remappr-onboard-btn) does.

| Fixture | Checks |
| --- | --- |
| `autocorrect.conf` | On-device autocorrect (TBL_AUTOCORRECT), typed through the Zephyr input shell |
| `ble_sysctrl.conf` + `ble_sysctrl_nrf52840dk_nrf52840.overlay` | The system-control report over BLE (with the `remappr-ble` snippet) |
| `dk_buttons_nrf52840dk_nrf52840.overlay` | A development kit's four buttons as a buttons-only keymap |
| `sysctrl_follower.conf` + `sysctrl_follower_nucleo_u575zi_q.overlay` | A follower forwarding system-control keys to its coordinator |
| `sysctrl_radio.conf` + `sysctrl_radio_nucleo_u5a5zj_q.overlay` | The system-control report over the 2.4 GHz uplink |
| `tier0.conf` + `tier0_nucleo_u5a5zj_q.overlay` | A breadboard rig: a 4-way switch, a push button and an encoder |
| `tier05.conf` + `tier05_ws2812_nucleo_u5a5zj_q.overlay` | A WS2812 strip, so lighting is visible (layer on tier 0) |
| `tier1.conf` + `tier1_adc_fader_nucleo_u5a5zj_q.overlay` | An analog fader driving RGB brightness (layer on tier 0.5) |
| `oled_enc.conf` + `oled_enc_nucleo_u5a5zj_q.overlay` | An SH1106 OLED + EC11 module (encoder part, three buttons) beside the bench14 matrix, strip, coprocessor and node bus |
| `unicode_shell.conf` + `unicode_nucleo_u5a5zj_q.overlay` | The `&unicode` emitter, driven through the input shell |

Before injecting key presses from a shell on a bench machine, make sure the
active config is a test keymap: injected keys type into the focused window.
