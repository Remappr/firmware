<!-- SPDX-License-Identifier: Apache-2.0 -->
# mouse bench fixtures

Configuration fragments for hardware-in-the-loop checks of
[`app/mouse`](../../../app/mouse). Test assets, not part of a product build.

- `shell.conf` — a console shell with Zephyr's `input` commands, so motion and
  wheel can be injected on a board with no sensor (the nRF52840 DK). Its four
  buttons are already mouse buttons in the board overlay.

```sh
HIL=$PWD/remappr-firmware/tests/hil/mouse
west build -b nrf52840dk/nrf52840 remappr-firmware/app/mouse -- \
	-Dmouse_EXTRA_CONF_FILE="radio_local.conf;$HIL/shell.conf"
```

Inject on the console (`input report <type> <code> <value> [sync]`, type 2 =
relative axis):

```
input report 2 0 40 0
input report 2 1 -10 1
```
