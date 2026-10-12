<!-- SPDX-License-Identifier: Apache-2.0 -->
# dongle

The 2.4 GHz USB receiver. It runs the TDMA beacon and the ESB receiver on top of
`lib/dongle_hub`, holds the bonds of the nodes paired to it, and presents one
composite USB HID device (keyboard, NKRO keyboard, mouse, consumer, system
control) to the host. One dongle serves several nodes; it merges their reports.

It also relays control traffic: the vendor HID interface is the host side of
the relay. The dongle answers its own verbs (list nodes, node info, open the
pairing window, forget a node, NKRO, link stats) and forwards everything else,
sealed, to the addressed node.

It has **no runtime config blob**: no config store, no dispatcher. Its settings
are build-time Kconfig plus the NKRO preference it stores itself.

## Hardware

Any Zephyr board with a 2.4 GHz radio the radio layer supports and a USB device
controller. Status LEDs come from the board's `led0`/`led2`/`led3` aliases. A
board whose bootloader owns part of the flash pins the settings partition away
from it (for example `pm_static_nrf52840dongle_nrf52840.yml`). Where it has
run: [tested microcontrollers](../../README.md#tested-microcontrollers).

## Build and flash

```sh
west build -p always -b <board> remappr-firmware/app/dongle
```

Flash it the way the board allows: a debug probe, or USB DFU for a USB-stick
board without a debug header (see
[`docs/hil/dongle-connect-bench.md`](../../docs/hil/dongle-connect-bench.md)).

## Status

Proven on hardware as the receiver for split devices (main MCU + radio
coprocessor) and for single-chip radio nodes, including relayed control reads. Dongle-side node
self-identification and remote pairing are still listed as unproven in the
bench procedure above.
