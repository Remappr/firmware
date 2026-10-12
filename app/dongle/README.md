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

## Boards

| Board | Notes |
| --- | --- |
| `nrf52840dongle/nrf52840` | The product target (Nordic USB dongle, open bootloader). Settings are pinned at 0x80000 by `pm_static_nrf52840dongle_nrf52840.yml` to stay clear of the bootloader. |
| `nrf52840dk/nrf52840` | Debug target with a UART console. |
| `native_sim` | Build check. |

## Build and flash

```sh
west build -p always -b nrf52840dongle/nrf52840 remappr-firmware/app/dongle
```

The dongle has no SWD header: flash it over USB DFU with `nrfutil` (see
[`docs/hil/dongle-connect-bench.md`](../../docs/hil/dongle-connect-bench.md)).

## Status

Proven on hardware as the receiver for the U5A5 + coprocessor split tier and for
single-chip nRF52840 nodes, including relayed control reads. Dongle-side node
self-identification and remote pairing are still listed as unproven in the
bench procedure above.
