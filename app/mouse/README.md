<!-- SPDX-License-Identifier: Apache-2.0 -->
# mouse

A standalone mouse. Zephyr input events (relative motion, buttons, wheel) are
coalesced by `lib/mouse` into one report per input sync and sent over USB, or
over the 2.4 GHz dongle with a radio build. Like every image it routes through
the host-link arbiter (USB first, then the dongle).

It has **no runtime config and no control interface** yet: CPI, acceleration
and the rest are build-time settings here. (`keyboard_node` already decodes a
mouse table from the config blob; this app does not read one.)

## Hardware

Any Zephyr board with a USB device controller and a pointer input that reports
Zephyr input events (a sensor driver, or buttons for testing), described in the
board overlay. `radio_local.conf` adds an on-chip 2.4 GHz radio. Where it has
been built: [tested microcontrollers](../../README.md#tested-microcontrollers).

## Build

```sh
west build -p always -b <board> remappr-firmware/app/mouse \
	[-- -Dmouse_EXTRA_CONF_FILE=radio_local.conf]
```

`radio_local.conf` adds the in-process 2.4 GHz radio (ESB) and its crypto. App
option: `REMAPPR_MOUSE_RELEASE_WAIT_MS` (see `Kconfig`).

## Status

Builds in CI. Not yet proven on hardware.
