<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Dongle (preset `dongle`)

The 2.4 GHz USB receiver. It runs the TDMA beacon and the ESB receiver on top of
`lib/dongle_hub`, holds the bonds of the nodes paired to it, and presents one
composite USB HID device (keyboard, NKRO keyboard, mouse, consumer, system
control) to the host. One dongle serves several nodes; it merges their reports.

It also relays control traffic: the vendor HID interface is the host side of
the relay. The dongle answers its own verbs (list nodes, node info, open the
pairing window, forget a node, NKRO, link stats) and forwards everything else,
sealed, to the addressed node.

## Configure

The dongle takes its own config blob, pushed to it directly (target 0) over the
vendor HID interface. A dongle config declares the dongle personality and
carries a `TBL_DONGLE` table (`lib/config_blob/include/remappr/config_blob.h`):

| Setting | Default (Kconfig) | Range |
| --- | --- | --- |
| Pairing window | `REMAPPR_DONGLE_PAIR_WINDOW_MS` (30 s) | 5 s – 10 min |
| PAIR_DONE replay grace | `REMAPPR_DONGLE_PAIR_DONE_REPLAY_MS` (2 s) | 0 – 30 s |
| HID failsafe (silent node → all keys up) | 100 ms | 50 ms – 2 s |
| Roster horizon (silent node → listed offline) | 1.5 s | 100 ms – 60 s, not below the failsafe |
| USB report-buffer wait | `REMAPPR_DONGLE_HID_SUBMIT_TIMEOUT_MS` (0 ms) | 0 – 50 ms |
| Keyboard routing | boot 6KRO | NKRO or boot 6KRO |

A setting the config leaves out keeps its default. A config for another device,
or with a value out of range, is refused at VALIDATE and the stored one stays
active. The live `SET_NKRO` verb still works; its choice stands until the next
config that sets NKRO is committed.

Not settable from a config on purpose: auto-pair (a bench-only Kconfig that
defeats the pair button) and the TDMA timing and channel seed, which every node
must share with the dongle.

From the command line:

```sh
python3 tools/control_cli/make_dongle_blob.py dongle.rmbc --version 2 \
	--pair-window-ms 60000 --failsafe-ms 150
python3 tools/control_cli/control_cli.py --pid 0x0002 push dongle.rmbc
```

The config lives in two 4 KiB slots (`config_a_partition` / `config_b_partition`
in the build's memory map) and survives a firmware update.

## Hardware

Any Zephyr board with a 2.4 GHz radio the radio layer supports and a USB device
controller. Status LEDs are `remappr,status-led` nodes in the board overlay.
The memory map is a config input (`-DREMAPPR_FLASHMAP`, see the
[app README](../../README.md#bootloader-and-memory-map)): it places MCUboot, the
image slots and the settings and config partitions, away from a USB
bootloader's pages where the board has one (`REMAPPR_FLASHMAP=nrf52840dongle`
for the nRF52840 Dongle). Where it has
run: [tested microcontrollers](../../../../README.md#tested-microcontrollers).

## Build and flash

```sh
west build -p always -b <board> --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=dongle \
	-DREMAPPR_FLASHMAP=<memory map overlay>
```

Flash it the way the board allows: a debug probe, or USB DFU for a USB-stick
board without a debug header (see
[`docs/hil/dongle-connect-bench.md`](../../../../docs/hil/dongle-connect-bench.md)).

A board whose devicetree lists a firmware update route software can enter (a
`remappr,fw-update` node, `dts/remappr/fw-update/`) can be updated without
pressing RESET. The nRF52840 Dongle does: its factory Nordic
bootloader enters USB DFU on a pin reset, and the dongle pulls its own RESET
line low through P0.19. `DONGLE.ENTER_BOOTLOADER` reboots it into the bootloader, and
`control_cli.py` does the whole round trip:

```sh
python tools/control_cli/control_cli.py update-dongle build/dongle/zephyr/zephyr.hex
```

It asks the dongle to enter its bootloader, packages the `.hex` (or takes a
ready `.zip`), loads it with `nrfutil`, then waits for the dongle to come back
and prints its device info. Config and bonds live in their own partitions and
survive. If an update stops halfway, load the package again with `nrfutil`
while the bootloader is still up, or press RESET to reach it by hand.

## Status

Proven on hardware as the receiver for split devices (main MCU + radio
coprocessor) and for single-chip radio nodes, including relayed control reads. Dongle-side node
self-identification and remote pairing are still listed as unproven in the
bench procedure above.
