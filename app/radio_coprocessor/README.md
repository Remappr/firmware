<!-- SPDX-License-Identifier: Apache-2.0 -->
# radio_coprocessor

The radio half of a split device. A main MCU without a radio (the STM32U5A5)
drives this image over SPI. The coprocessor runs the whole 2.4 GHz link locally
— the link core (`lib/radio_link`), ESB, the session crypto and the bond — and
exchanges input reports, control frames and status with the main MCU through
the SPI link (`lib/spi_link`, versions 2 and 3, credit flow control).

BLE on the split tier is a different image (Zephyr's stock `hci_spi`), not this
one.

It has **no config blob of its own**: it follows the main MCU, which owns the
configuration. Build-time options (credit windows and period, SPI slave stack,
the opt-in always-armed SPIS backend) are in `Kconfig`.

## Boards

| Board | Notes |
| --- | --- |
| `nrf52840dk/nrf52840` | The bench coprocessor (SPI wired to the U5A5 Nucleo). |
| `nrf54l15dk/nrf54l15/cpuapp` | The intended production coprocessor. Builds in CI; not run on hardware. |

## Build and flash

```sh
west build -p always -b nrf52840dk/nrf52840 remappr-firmware/app/radio_coprocessor
```

Flash `merged.hex` without a chip erase so the bond survives. Reset the main
MCU afterwards so the SPI link renegotiates.

## Status

Proven on hardware with the U5A5 main MCU and the dongle: SPI link
negotiation, coprocessor reset recovery, relayed control reads and keyboard
reports. See
[`docs/hil/2026-10-audit-verification.md`](../../docs/hil/2026-10-audit-verification.md).
