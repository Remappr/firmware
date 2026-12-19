<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Building with JSON

A Remappr device can be described entirely in JSON. Two JSON files take part,
at two different times:

| JSON | Describes | Used | Becomes |
| --- | --- | --- | --- |
| **Device JSON** (`device.json`) | What the hardware *is*: controller, pins, matrix, LEDs, encoders, sensors, memory map | At build time | A board-gen **bundle**: a devicetree shield, a memory map and a `build.json` recipe |
| **Config JSON** | What the device *does*: keymap, layers, behaviors, combos, macros, lighting, part settings, link profile, cluster roles | At run time | An `RMBC` blob pushed to the running device |

The firmware never parses JSON. Board-gen turns the device JSON into files the
build consumes, and the Remappr app compiles the config JSON into a blob the
firmware validates and decodes.

This guide covers both halves. To build without any JSON, see
[building without JSON](Building-Without-JSON).

## Before you start

You need a west workspace with this repo as its manifest, a Python venv with
Zephyr's requirements and a Zephyr SDK toolchain. The steps are in
[[Getting Started|Getting-Started]]. All commands below
run from the workspace root (the directory holding `remappr-firmware/`).

```sh
source .venv/bin/activate
export ZEPHYR_BASE=$PWD/zephyr
```

## 1. Get a bundle

A **bundle** is board-gen's output for one device:

```text
<bundle>/
├── <shield>.build.json             # or build.json: the build recipe
├── boards/shields/<shield>/        # the device as a Zephyr shield
│   ├── Kconfig.shield
│   ├── Kconfig.defconfig
│   └── <shield>.overlay            # matrix, keymap, LEDs, encoders, update route, ...
└── flashmap/<controller>.overlay   # the memory map (MCUboot, app slots, config slots)
```

There are two ways to get one.

### A catalog device

The workspace already carries the boards catalog as the west module
`remappr_boards` (`modules/remappr-boards`). Its `generated/` directory is a
ready bundle holding every catalog device:

```sh
ls modules/remappr-boards/generated/*.build.json
```

Each `<shield>.build.json` builds one device (for example
`remappr_proto_matrix_u5a5.build.json` or `remappr_split_u5.build.json`).
Its device JSON is in `modules/remappr-boards/devices/remappr/<device>/`.

### Your own device

1. Write a `device.json` for it. The catalog's tools start one for you and
   check it:

   ```sh
   cd modules/remappr-boards
   tools/new-device                                   # asks maker, device, name, personality, controller, pins
   tools/explain devices/<maker>/<device>/device.json # shows it with every default filled in
   tools/check all
   ```

   The catalog's README (`modules/remappr-boards/README.md`) explains
   the JSON rules, the controller and part files, and the lint checks (pins used
   twice, reserved pins, USB endpoint budget, missing memory maps).

2. Run board-gen (part of the Remappr client and app) on it. It writes the
   bundle: the shield, the memory map and the `build.json`. You can keep the
   bundle anywhere; it does not have to live in this repo.

## 2. The build recipe (`build.json`)

`build.json` lists one entry per firmware image the device needs. A
single-board keyboard has one image; a split device whose radio sits on a
coprocessor has one per chip.

```json
{
  "format": 1,
  "images": [
    {
      "name": "main",
      "app": "app/remappr",
      "board": "nucleo_u5a5zj_q",
      "preset": "keyboard",
      "shield": "remappr_split_u5",
      "snippets": ["remappr-radio-spi"],
      "extraConf": [],
      "sysbuild": {},
      "flashmap": "flashmap/nucleo_u5a5zj_q.overlay"
    }
  ]
}
```

| Field | Meaning | Becomes |
| --- | --- | --- |
| `format` | Recipe format. The tool reads format `1` and refuses any other. | — |
| `name` | Image name; the build directory is `<out>/<name>` | `-d <out>/<name>` |
| `app` | App directory, relative to the firmware tree. Always `app/remappr`. | the app argument |
| `board` | Zephyr board target | `-b <board>` |
| `preset` | Which image: `keyboard`, `mouse`, `joystick`, `dongle`, `coproc` | `-DFILE_SUFFIX=<preset>` |
| `shield` | The generated shield's name | `-Dremappr_SHIELD=<shield>` |
| `snippets` | Build add-ons (transports, roles, release profile) | `-D<image>_SNIPPET=<a;b>` (the app image only) |
| `extraConf` | Kconfig fragments, relative to the bundle | `-Dremappr_EXTRA_CONF_FILE=<a;b>` |
| `sysbuild` | Sysbuild options without the `SB_CONFIG_` prefix: `"y"`, `"n"`, a number or a string | `-DSB_CONFIG_<NAME>=<value>` |
| `flashmap` | Memory map overlay, relative to the bundle | `-DREMAPPR_FLASHMAP=<path>` |

The bundle directory is always passed as `-DBOARD_ROOT=<bundle>` so Zephyr
finds the shield. Sysbuild strings are quoted for you
(`"REMAPPR_HW_ID": "acme/pad/main@2"` becomes `-DSB_CONFIG_REMAPPR_HW_ID="acme/pad/main@2"`).

## 3. Build

`tools/recipe/build_from_json.py` turns the recipe into `west build` commands:

```text
build_from_json.py [-h] [--out OUT] [--fw FW] [--run] recipe

  recipe      bundle dir (holding build.json) or build.json
  --out OUT   build dir root (one subdir per image), default: build
  --fw FW     firmware tree (default: the tree the script is in)
  --run       run the builds
```

Pass either a `build.json` file, or a bundle directory that holds a file named
exactly `build.json`. The catalog names its recipes `<shield>.build.json`, so
pass those as files.

### Print the commands first

Without `--run` the tool only prints one `west build` per image. Check them,
or copy them into your own scripts:

```sh
python3 remappr-firmware/tools/recipe/build_from_json.py \
	modules/remappr-boards/generated/remappr_split_u5.build.json --out builds/split_u5
```

```text
west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/split_u5/main \
	<ws>/remappr-firmware/app/remappr -S remappr-radio-spi -- -DFILE_SUFFIX=keyboard \
	-DBOARD_ROOT=<ws>/modules/remappr-boards/generated -Dremappr_SHIELD=remappr_split_u5 \
	-DREMAPPR_FLASHMAP=<ws>/modules/remappr-boards/generated/flashmap/nucleo_u5a5zj_q.overlay
```

(The tool prints each command on one line with absolute paths; it is wrapped
here.)

### Build every image

```sh
python3 remappr-firmware/tools/recipe/build_from_json.py \
	modules/remappr-boards/generated/remappr_proto_matrix_u5a5.build.json \
	--out builds/proto_u5a5 --run
```

`--run` prints each command and then runs it, stopping at the first failure.
Every build is pristine (`-p always`) and uses sysbuild, so MCUboot is built
alongside the app unless the recipe sets `"REMAPPR_MCUBOOT": "n"`.

The outputs of image `main` land in `builds/proto_u5a5/main/`:

| File | What it is |
| --- | --- |
| `merged.hex` | Every image in one file (on nRF targets) |
| `mcuboot/zephyr/zephyr.hex` | MCUboot |
| `remappr/zephyr/zephyr.signed.hex` / `.signed.bin` | The app, signed for MCUboot |
| `remappr/zephyr/zephyr.uf2` | The app as UF2, on boards with a UF2 bootloader |

Flashing is in
[Flashing and configuration](Flashing-and-Configuration).

## 4. Add snippets

Snippets add transports and roles on top of what the device JSON describes.
Put them in the recipe's `snippets` list so every build of the device gets
them:

```json
"snippets": ["remappr-ble", "remappr-release"]
```

| Snippet | Adds |
| --- | --- |
| `remappr-radio-local` | 2.4 GHz on the SoC's own radio (single-chip; the radio family follows the SoC) |
| `remappr-radio-spi` | 2.4 GHz through an external radio coprocessor over SPI |
| `remappr-dongle-radio` | The dongle's radio family and pairing crypto (every dongle) |
| `remappr-esb-peer` | The other half of a split over ESB (with `remappr-radio-local` and an esb-peer cluster port) |
| `remappr-ble-peer` | The other half of a split over BLE (with `remappr-ble` and a ble-peer cluster port) |
| `remappr-ble` | BLE HID with multi-host profiles and the BLE control service |
| `remappr-node-bus-main` | This node is the fixed node-bus coordinator |
| `remappr-failover-degrade` | Followers go standalone when the coordinator is lost |
| `remappr-failover-election` | Scored coordinator election and failover |
| `remappr-hid-mouse` | A mouse HID interface on a keyboard (pointer keys) |
| `remappr-onboard-btn` | A development board's user button as an extra bench input |
| `remappr-release` | Release profile: control auth and watchdog on, dev conveniences off, your signing key |

Rules:

- `remappr-radio-spi` and `remappr-ble` are mutually exclusive: a radio
  coprocessor runs one personality at a time.
- `remappr-radio-local` and `remappr-radio-spi` are mutually exclusive: the
  radio is on the SoC or on a coprocessor.
- `remappr-failover-degrade` and `remappr-failover-election` are mutually
  exclusive.
- Put `remappr-release` **last**, so its settings win.

To try a snippet once without editing the recipe, print the commands, add it to
the `-Dremappr_SNIPPET=` list (or add `-Dremappr_SNIPPET=<snippet>` after the
`--`), and run the result yourself. Snippets are scoped to the app image: `-S`
would apply them to MCUboot as well.

## 5. Release builds from JSON

A release build needs the `remappr-release` snippet and your own MCUboot signing key.
Add both to the recipe:

```json
"snippets": ["remappr-release"],
"sysbuild": {"BOOT_SIGNATURE_KEY_FILE": "/home/me/keys/remappr-u5.pem"}
```

The tool quotes the path as a Kconfig string. Keep the key outside this
repository; the build refuses a key inside it or MCUboot's published dev keys.
Details: [release builds](Release-Builds).

## 6. Configure the device at run time (config JSON → RMBC)

A freshly flashed device runs its compiled-in default keymap. Everything it
*does* comes from a config blob you push later, with no rebuild:

```text
config JSON ──(Remappr app / compiler)──► cfg.rmbc ──(USB, BLE or dongle relay)──► device
```

1. **Edit and compile.** The Remappr app edits the config JSON, validates it
   against the device's capabilities and compiles it into an `RMBC` blob. The
   schema and the JSON→RMBC compiler live in the client package
   ([`remapprClientFirmware`](https://github.com/Wolffyx/remapprClientFirmware),
   `src/config/`).
2. **Push.** The app pushes the blob over the control plane. From a terminal,
   `tools/control_cli` does the same with a compiled blob:

   ```sh
   cd remappr-firmware/tools/control_cli
   python3 control_cli.py info               # which device, role and personality
   python3 control_cli.py push cfg.rmbc      # stage, validate, commit
   python3 control_cli.py config-meta        # the active config's header
   python3 control_cli.py pull current.rmbc  # read the active config back
   python3 control_cli.py rollback           # back to the previous config
   ```

   Add `--seal` on a release build (control auth on).

A blob is staged into the inactive config slot and becomes active only when it
is complete and valid, so a failed push leaves the old config running. A blob
that asks for hardware the device lacks is refused. If a config crash-loops
the device, safe mode brings up a recovery keymap and the control channel so
you can push a good one
([safe mode and config slots](https://github.com/Wolffyx/Ramappr-firmware/blob/main/docs/standards/safe-mode-and-config-slots.md)).

## Troubleshooting

| Message | Cause and fix |
| --- | --- |
| `build_from_json: build.json format N, this tool reads 1` | The recipe was written by a newer board-gen. Update this repo. |
| `build_from_json: 'images'` (or another field name) | The recipe lacks a required field (`images`, `name`, `app`, `board`, `preset`). Regenerate it. |
| `No such file or directory: '<dir>/build.json'` | A bundle directory was passed but its recipe is named `<shield>.build.json`. Pass the file instead. |
| `REMAPPR_FLASHMAP: <path> not found` | The `flashmap` path in the recipe does not exist in the bundle. |
| `No config_a_partition in the devicetree` | The image has no memory map. Add `flashmap` to the recipe. |
| Shield not found | The shield directory must be `<bundle>/boards/shields/<shield>/` and `shield` must match its name. |

## See also

- [Building on GitHub](Building-On-GitHub): the same build on GitHub Actions,
  from a repo holding only `device.json`.
- [Building without JSON](Building-Without-JSON): the same builds with plain
  `west build`, and a hand-written shield.
- [Building and testing](https://github.com/Wolffyx/Ramappr-firmware/blob/main/docs/firmware/building-and-testing.md): workspace, unit tests, the
  cluster simulator.
- [`app/remappr/README.md`](https://github.com/Wolffyx/Ramappr-firmware/blob/main/app/remappr/README.md): presets, bootloader and
  memory map.
- [Release builds](Release-Builds).
