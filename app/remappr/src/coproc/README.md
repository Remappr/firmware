<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Radio coprocessor (preset `coproc`)

The radio half of a split device. A main MCU without a suitable radio drives
this image over SPI. The coprocessor runs the whole 2.4 GHz link locally
— the link core (`lib/radio_link`), ESB, the session crypto and the bond — and
exchanges input reports, control frames and status with the main MCU through
the SPI link (`lib/spi_link`, versions 2 and 3, credit flow control).

BLE on the split tier is a different image (Zephyr's stock `hci_spi`), not this
one.

It has **no config blob of its own**: it follows the main MCU, which owns the
configuration. The radio settings of that config (`TBL_RADIO`: auto-pair,
sends per input change, keepalive, beacon loss) arrive as `SET_RADIO_CONFIG`
after every SPI link negotiation and on every COMMIT, so a reset of this chip
runs on build defaults only until the handshake completes. Build-time options
(credit windows and period, SPI slave stack, the opt-in always-armed SPIS
backend) are in `Kconfig` next to this file.

## Hardware

Any Zephyr board with a 2.4 GHz radio the radio layer supports and an SPI slave
(SPIS) plus a data-ready GPIO toward the main MCU, wired in a devicetree overlay
(`remappr_coproc` node; the bench boards' wiring is in `tests/rigs/coproc/`). Where it has run:
[tested microcontrollers](../../../../README.md#tested-microcontrollers).

## Build and flash

```sh
west build -p always -b <board> --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc
```

Flash `merged.hex` without a chip erase so the bond survives. Reset the main
MCU afterwards so the SPI link renegotiates.

## Status

Proven on hardware with a main MCU and the dongle: SPI link negotiation,
coprocessor reset recovery, relayed control reads and keyboard reports, and
the radio settings from the main MCU's config (applied on COMMIT, again after a
reset of either chip, auto-pair on and off). See
[`docs/hil/2026-10-audit-verification.md`](../../../../docs/hil/2026-10-audit-verification.md).
