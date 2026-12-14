<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Getting Started

This page sets up everything you need to build Remappr firmware: a west
workspace, Python tools and a Zephyr SDK toolchain. Then it helps you choose
how to build.

## Prerequisites

- **Linux, macOS or Windows** with Git, Python 3.10 or newer, CMake 3.20 or
  newer, Ninja and the device tree compiler (`dtc`). Zephyr's
  [Getting Started Guide](https://docs.zephyrproject.org/latest/develop/getting_started/index.html)
  lists the packages for each OS.
- **west**, Zephyr's meta-tool: `pip install west`.
- **A Zephyr SDK toolchain** for your target (ARM for STM32 and nRF chips).
  Install it as Zephyr's guide describes (`west sdk install` once the
  workspace exists, or the SDK bundle from the Zephyr SDK releases).
- **Flashing tools** for your board, see
  [[Flashing and Configuration|Flashing-and-Configuration]].

## Create the workspace

The firmware repository is the west *manifest* of its workspace: it pins the
nRF Connect SDK (Nordic's Zephyr distribution, v3.3.0), its modules and the
Remappr boards catalog (`modules/remappr-boards`).

```sh
mkdir remappr-ws && cd remappr-ws
git clone https://github.com/Wolffyx/Ramappr-firmware.git remappr-firmware
west init -l remappr-firmware
west update
```

`west update` downloads several GB; it takes a while the first time.

## Python environment

```sh
python3 -m venv .venv
source .venv/bin/activate
pip install west
pip install -r zephyr/scripts/requirements.txt
export ZEPHYR_BASE=$PWD/zephyr
```

Activate the venv and set `ZEPHYR_BASE` in every new shell before building.

## Check the setup

A pristine build of a catalog keyboard proves the toolchain works:

```sh
west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/first remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_u5a5 \
	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q
```

It ends with the image sizes and leaves the outputs in `builds/first/`.

The unit tests run on `native_sim`, with no hardware:

```sh
remappr-firmware/tools/dev/twister.sh
```

## JSON or manual?

Both paths produce the same firmware. They differ in how you describe the
hardware.

| | [[Building With JSON|Building-With-JSON]] | [[Building Without JSON|Building-Without-JSON]] |
| --- | --- | --- |
| Hardware description | A `device.json`; board-gen writes the shield, memory map and `build.json` | You pick the options, and write a devicetree shield by hand if your hardware is new |
| Build command | `build_from_json.py <recipe> --run` builds every image | One `west build` per image |
| Good for | Catalog devices, makers who prefer data over devicetree, multi-image devices | Firmware development, bench builds, full control |

Either way, what the device *does* (keymap, behaviors, lighting, …) is set at
run time by pushing a config, see
[[Flashing and Configuration|Flashing-and-Configuration]].

## Words used in this wiki

| Term | Meaning |
| --- | --- |
| **Preset** | Which image to build: `keyboard`, `mouse`, `joystick`, `dongle`, `coproc` or `sim` (`-DFILE_SUFFIX=<preset>`) |
| **Board** | The Zephyr board target of the controller (`-b nucleo_u5a5zj_q`) |
| **Shield** | The device itself in devicetree: matrix, default keymap, LEDs, encoders, sensors (`-Dremappr_SHIELD=<name>`) |
| **Memory map** | The flash partitions MCUboot and the app share (`-DREMAPPR_FLASHMAP=...`) |
| **Snippet** | A build add-on: a transport, a cluster role or the release profile (`-S <snippet>`) |
| **Bundle** | Board-gen's output for one device: shield + memory map + `build.json` |
| **RMBC blob** | The compiled runtime config the device stores and runs |
