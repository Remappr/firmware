<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Flashing and Configuration

Once an image is built (see [[Building With JSON|Building-With-JSON]] or
[[Building Without JSON|Building-Without-JSON]]), you flash it once, then
change what the device does at any time by pushing a config. No rebuild is
needed for a new keymap.

## What a build produces

Builds use sysbuild, so a build directory holds one subdirectory per image:

| File (under the build directory) | What it is |
| --- | --- |
| `mcuboot/zephyr/zephyr.hex` | The MCUboot bootloader |
| `remappr/zephyr/zephyr.signed.hex`, `.signed.bin` | The app, signed for MCUboot |
| `remappr/zephyr/zephyr.hex` | The app, unsigned (a build with `SB_CONFIG_REMAPPR_MCUBOOT=n`) |
| `remappr/zephyr/zephyr.uf2` | The app as UF2, on boards with a UF2 bootloader |
| `merged.hex` | Every image in one file (nRF targets) |

The first time, flash **both** MCUboot and the app. Later updates replace only
the app.

## Flashing

### `west flash` (any board with a debug probe)

`west flash` uses the board's default runner and, for a sysbuild build,
flashes every image in the right order:

```sh
west flash -d builds/<name>
```

To pick the runner yourself:

```sh
west flash -d builds/<name> --runner jlink           # SEGGER J-Link (nRF DKs, external J-Link)
west flash -d builds/<name> --runner stm32cubeprogrammer
```

`west flash --context -d builds/<name>` lists the runners the board supports.

### ST-LINK (STM32 Nucleo boards)

The Nucleo boards have an on-board ST-LINK. If `west flash` cannot program
your chip, the open-source `st-flash` (stlink 1.8 or newer) can. Each `.hex`
carries its own addresses, so flash the two files one after the other:

```sh
st-flash --connect-under-reset --format ihex write builds/<name>/mcuboot/zephyr/zephyr.hex
st-flash --connect-under-reset --format ihex write builds/<name>/remappr/zephyr/zephyr.signed.hex
```

The Nucleo needs its IDD (current-measurement) jumper fitted, or the target
gets no power even though the ST-LINK enumerates.

### J-Link (nRF development kits)

nRF52840 and nRF54 DKs carry an on-board J-Link. `west flash` handles them.
To flash by hand with SEGGER's `JLinkExe`:

```sh
printf 'si SWD\nspeed 4000\nconnect\nloadfile %s\nr\ng\nq\n' \
	"$PWD/builds/<name>/merged.hex" | JLinkExe -device nRF52840_xxAA -if SWD -speed 4000 -autoconnect 1
```

On an nRF52840, a chip erase leaves the debug port locked, and the next
J-Link connection offers to unlock it by mass-erasing the flash. `west flash`
handles this for you; with raw `JLinkExe`, add `w4 0x10001208 0xFFFFFF5A`
after `loadfile` to keep the debug port open after reset.

### UF2 (Pro Micro style nRF52840 boards)

Boards built for `promicro_nrf52840/nrf52840/uf2` ship with a UF2 bootloader:

1. Double-tap the reset button (or short RST to GND twice). A USB drive
   appears.
2. Copy `builds/<name>/remappr/zephyr/zephyr.uf2` to it. The board reboots
   into the new firmware when the copy finishes.

### Nordic USB DFU (nRF52840 Dongle stick)

The nRF52840 Dongle has no debug header; its factory bootloader takes a DFU
package over USB with `nrfutil`. Once Remappr runs on it, `control_cli` does
the whole round trip without pressing RESET: it reboots the dongle into its
bootloader, loads the package and waits for the dongle to come back.

```sh
python3 remappr-firmware/tools/control_cli/control_cli.py update-dongle <package.remappr-fw | dfu.zip>
```

Config and bonds live in their own partitions and survive. If an update stops
halfway, press RESET to reach the bootloader and load the package again.

### MCUboot USB DFU (opt-in)

A build with `-DSB_CONFIG_REMAPPR_MCUBOOT_DFU_USB=y` gives MCUboot its own USB
DFU mode, for chips with no ROM USB bootloader. Hold the board's
`mcuboot-button0` at reset (or leave no bootable image) and MCUboot appears as
`1209:0005` "Remappr Bootloader". Load the signed app with `dfu-util`:

```sh
dfu-util -l                                              # find the device and its alt setting
dfu-util -d 1209:0005 -a <alt> -D builds/<name>/remappr/zephyr/zephyr.signed.bin
```

On Linux, the udev rules in `tools/udev/` give your user access (they match
MCUboot's DFU mode by its product name, whatever its USB IDs).

### Updating a running device

A device that runs Remappr reports the update routes it supports (its own
slot, USB DFU, the chip's ROM bootloader, UF2, Nordic DFU). `control_cli` picks
one and does the update from a firmware package:

```sh
cd remappr-firmware/tools/control_cli
python3 control_cli.py fw-info                         # firmware, routes, slots
python3 control_cli.py update <package>.remappr-fw     # update with a package
python3 control_cli.py update --resume                 # carry on with a cached update
python3 control_cli.py update --previous               # put back the previous package
python3 control_cli.py update-status
```

`--route` forces one route kind (`remappr-slot`, `usb-dfu`, `usb-dfuse`,
`nordic-dfu`, `uf2`). For bench work, `--image <file>` loads a raw signed
image, DFU `.zip` or `.uf2` with no package checks.

## Runtime configuration: JSON → RMBC

What a device does — keymap, layers, behaviors, combos, macros, lighting, part
settings, link profile, cluster roles — is a config blob, not part of the
firmware image:

```text
config JSON ──(Remappr app: schema + compiler)──► RMBC blob ──(USB / BLE / dongle relay)──► device
```

- **The Remappr app** edits the JSON, validates it against the device's
  reported capabilities, compiles it and pushes the blob. The schema and the
  JSON→RMBC compiler live in the client package
  ([`remapprClientFirmware`](https://github.com/Remappr/clientFirmware),
  `src/config/`).
- **The device** stages the blob into its inactive config slot and switches
  only when the blob is complete and valid. A failed push leaves the old config
  running. A blob that asks for hardware the device does not have is refused.
- **Safe mode** protects against a config that crash-loops the device: after
  repeated failed boots, or when the safe-boot button is held at power-on, the
  device starts a recovery keymap (a mouse or joystick: its built-in settings)
  with the USB control channel, so you can always push a good config.

A freshly flashed device with no stored config runs the default keymap from
its shield.

## Talking to a live device: `control_cli`

`tools/control_cli/control_cli.py` is the reference host client. It talks to
the device's vendor HID interface (no driver needed): hidraw on Linux, hidapi
elsewhere.

### Setup

- Python 3.10 or newer.
- Linux reads `/dev/hidraw*` directly; elsewhere `pip install hidapi`.
- `pip install cryptography` for `--seal` (release builds).
- On Linux, the udev rules in `tools/udev/` (see its README). They find a
  Remappr device by its control interface, not by USB vendor ID, so boards with
  their own IDs work too.

### Everyday commands

```sh
cd remappr-firmware/tools/control_cli
python3 control_cli.py info               # device info, role, personality, hardware
python3 control_cli.py manifest           # namespaces and verbs the device serves
python3 control_cli.py limits             # chunk sizes and maximum config size

python3 control_cli.py push cfg.rmbc      # stage, validate and commit a config
python3 control_cli.py config-meta        # the active config's header
python3 control_cli.py pull current.rmbc  # read the active config back
python3 control_cli.py rollback           # back to the config before the last commit

python3 control_cli.py get-layout         # key positions and sizes
python3 control_cli.py layer-state        # active layers
python3 control_cli.py monitor            # live input events (Ctrl-C to stop)
python3 control_cli.py diag               # diagnostics frame
```

### Which device a command reaches

With no `--pid` or `--hidraw`, the CLI asks every Remappr control interface
for its role and personality and routes the command: dongle verbs
(`list-nodes`, `pair-window`, `link-stats`, …) and any `--short-id` target go
to the dongle, which relays to that node; keyboard, mouse and joystick verbs go
to the device with that personality; the rest go to the one attached node. If
it cannot decide, it lists what it found: pick one with `--pid 0x....` or
`--hidraw /dev/hidrawN`.

```sh
python3 control_cli.py list-nodes                     # nodes paired to the dongle
python3 control_cli.py get-layout --short-id 0x0007   # a node, relayed through the dongle
```

### Release builds: `--seal`

A release build turns on control authentication: plaintext changes are refused
with `ERR_AUTH`. Add `--seal` and the CLI opens an authenticated session and
seals every change. Reads stay plaintext.

```sh
python3 control_cli.py --seal push cfg.rmbc
```

`python3 control_cli.py --help` lists every command; `<command> --help` shows
its options.
