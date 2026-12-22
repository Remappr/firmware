<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Building without JSON

You do not need a device JSON or board-gen to build Remappr. Every image is a
plain `west build` of one app, `app/remappr`, with a few options. This guide
shows how to pick them, and how to describe your own hardware in devicetree by
hand.

To build from a device JSON instead, see
[building with JSON](Building-With-JSON).

## Before you start

You need a west workspace with this repo as its manifest, a Python venv with
Zephyr's requirements and a Zephyr SDK toolchain. The steps are in
[[Getting Started|Getting-Started]]. All commands below
run from the workspace root (the directory holding `remappr-firmware/`).

```sh
source .venv/bin/activate
export ZEPHYR_BASE=$PWD/zephyr
```

## The command

```sh
west build -p always --sysbuild -b <board> -d builds/<name> remappr-firmware/app/remappr \
	[-S <snippet> ...] -- \
	-DFILE_SUFFIX=<preset> \
	[-Dremappr_SHIELD=<shield>] \
	[-DREMAPPR_FLASHMAP=<controller>[:<map>] | <overlay file>] \
	[-Dremappr_EXTRA_CONF_FILE=<fragment.conf>] \
	[-DSB_CONFIG_<option>=<value>]
```

- Everything before `--` is a `west` option: the board, the build directory,
  snippets.
- Everything after `--` is a CMake option.
- Sysbuild names the app image `remappr`, so options for the app alone carry
  the `remappr_` prefix (`-Dremappr_SHIELD`, `-Dremappr_EXTRA_CONF_FILE`,
  `-Dremappr_EXTRA_DTC_OVERLAY_FILE`). Options for sysbuild itself carry
  `SB_CONFIG_`.

The sections below go through each piece.

## 1. Board (`-b`)

Any Zephyr board target with the peripherals the image needs. These have been
run or built in CI:

| Board target | Chip |
| --- | --- |
| `nucleo_u5a5zj_q` | STM32U5A5 |
| `nucleo_u575zi_q` | STM32U575 |
| `nrf52840dk/nrf52840` | nRF52840 |
| `nrf52840dongle/nrf52840` | nRF52840 (USB stick) |
| `promicro_nrf52840/nrf52840/uf2` | nRF52840 (Pro Micro footprint, UF2 bootloader) |
| `nrf54lm20dk/nrf54lm20a/cpuapp` | nRF54LM20A |

`app/remappr/boards/<board>_<preset>.overlay` / `.conf` hold controller facts
only (HID set, status LEDs, safe-boot button, update route, watchdog, USB
limits). A board with no file there still builds: its hardware facts come from
the devicetree (`app/remappr/Kconfig.hw`).

## 2. Preset (`-DFILE_SUFFIX`)

The preset picks the image. Zephyr then takes `prj_<preset>.conf`,
`boards/<board>_<preset>.*` and `sysbuild_<preset>.conf`.

| Preset | Image | Needs |
| --- | --- | --- |
| `keyboard` | Keyboard node: standalone, cluster coordinator or follower | Key inputs, USB; optional radio, BLE, node bus, LEDs |
| `mouse` | Mouse | A pointer sensor, USB; optional radio |
| `joystick` | Gamepad or flight stick | Analog axes, buttons, USB; optional radio |
| `dongle` | 2.4 GHz USB receiver | A 2.4 GHz radio, USB |
| `coproc` | Radio coprocessor for a split device | A 2.4 GHz radio, an SPI slave |
| `sim` | Cluster simulator node (`native_sim` test harness) | — |

On-chip 2.4 GHz for a node adds a fragment from the app directory:

```sh
-Dremappr_SNIPPET=remappr-radio-local   # on-chip 2.4 GHz, any preset
```

Each image's README has more: [keyboard](https://github.com/Remappr/firmware/blob/main/app/remappr/src/node/keyboard/README.md),
[mouse](https://github.com/Remappr/firmware/blob/main/app/remappr/src/node/mouse/README.md),
[joystick](https://github.com/Remappr/firmware/blob/main/app/remappr/src/node/joystick/README.md),
[dongle](https://github.com/Remappr/firmware/blob/main/app/remappr/src/dongle/README.md),
[coproc](https://github.com/Remappr/firmware/blob/main/app/remappr/src/coproc/README.md),
[sim](https://github.com/Remappr/firmware/blob/main/app/remappr/src/sim/README.md).

## 3. Shield (`-Dremappr_SHIELD`)

The shield is the device itself in devicetree: its matrix, default keymap,
LEDs, encoders and sensors. The catalog module (`modules/remappr-boards`)
already provides the shields of every catalog device, and Zephyr finds them
with no extra option:

```sh
ls modules/remappr-boards/generated/boards/shields/
```

For your own hardware, write a shield ([section 6](#6-describe-your-own-hardware)).
A `dongle` or `coproc` image usually needs no shield.

## 4. Memory map (`-DREMAPPR_FLASHMAP`)

The memory map holds the partitions MCUboot and the app share
(`boot_partition`, `slot0_partition`, `slot1_partition`, `config_a_partition`,
`config_b_partition`, `storage_partition`). Sysbuild applies it to both. Give
it as:

- **a controller name**, `<controller>[:<map>]`, looked up in the catalog as
  `controllers/*/<controller>/flashmap/<map>.overlay` (`<map>` defaults to
  `default`; exactly one match or the build stops):

  ```sh
  -DREMAPPR_FLASHMAP=nucleo_u5a5zj_q
  -DREMAPPR_FLASHMAP=nrf52840dk:store    # a named, non-default map
  ```

- **a file**: anything containing `/` or ending in `.overlay`. A relative path
  is taken from `app/remappr/`, so prefer an absolute one:

  ```sh
  -DREMAPPR_FLASHMAP=$PWD/my-board/flashmap.overlay
  ```

Without it the build uses the board's own partitions. A keyboard, mouse,
joystick or dongle image **refuses to build** without a `config_a_partition`,
so a forgotten map cannot silently lose the config store. To build one with no
config store on purpose (it runs on its compiled-in config and refuses config
pushes), add `-Dremappr_CONFIG_REMAPPR_NO_CONFIG_STORE=y`.

## 5. Snippets (`-S`)

Snippets add transports and roles. They go **before** `--`.

| Snippet | Adds |
| --- | --- |
| `remappr-radio-local` | 2.4 GHz on the SoC's own radio (single-chip; the radio family follows the SoC) |
| `remappr-radio-spi` | 2.4 GHz through an external radio coprocessor over SPI |
| `remappr-dongle-radio` | The dongle's radio family and pairing crypto (every dongle) |
| `remappr-esb-peer` | The other half of a split over ESB (with `remappr-radio-local` and an esb-peer cluster port) |
| `remappr-ble-peer` | The other half of a split over BLE (with `remappr-ble` and a ble-peer cluster port) |
| `remappr-ble` | BLE HID with multi-host profiles and the BLE control service: a keyboard, a mouse, or the keys of a joystick (no gamepad report yet) |
| `remappr-node-bus-main` | This node is the fixed node-bus coordinator |
| `remappr-failover-degrade` | Followers go standalone when the coordinator is lost |
| `remappr-failover-election` | Scored coordinator election and failover |
| `remappr-hid-mouse` | A mouse HID interface on a keyboard (pointer keys) |
| `remappr-onboard-btn` | A development board's user button as an extra bench input |
| `remappr-release` | Release profile: control auth and watchdog on, dev conveniences off, your signing key |

`remappr-radio-spi` and `remappr-ble` cannot be combined, nor can the two
failover snippets. Put `remappr-release` last.

## Examples

All of these run from the workspace root.

A catalog keyboard on an STM32U5A5 Nucleo, USB only:

```sh
west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/proto_u5a5 remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_u5a5 \
	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q
```

The same keyboard with its radio on a coprocessor, and the coprocessor image
for an nRF52840 DK:

```sh
west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/split_main remappr-firmware/app/remappr \
	-S remappr-radio-spi -- \
	-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_split_u5 -DREMAPPR_FLASHMAP=nucleo_u5a5zj_q

west build -p always --sysbuild -b nrf52840dk/nrf52840 -d builds/split_coproc remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=coproc -DREMAPPR_FLASHMAP=nrf52840dk \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/coproc/nrf52840dk.overlay
```

A single-chip nRF52840 keyboard with on-chip 2.4 GHz next to USB, without
MCUboot, using the DK's `store` memory map:

```sh
west build -p always --sysbuild -b nrf52840dk/nrf52840 -d builds/kbd_52840_radio remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_nrf52840dk \
	-Dremappr_SNIPPET=remappr-radio-local \
	-DREMAPPR_FLASHMAP=nrf52840dk:store -DSB_CONFIG_REMAPPR_MCUBOOT=n
```

A BLE keyboard on an nRF54LM20 DK (bench rig overlay for the keys):

```sh
west build -p always --sysbuild -b nrf54lm20dk/nrf54lm20a/cpuapp -d builds/kbd_54_ble remappr-firmware/app/remappr \
	-S remappr-ble -- \
	-DFILE_SUFFIX=keyboard -DREMAPPR_FLASHMAP=nrf54lm20dk \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/keyboard/nrf54lm20dk.overlay
```

A 2.4 GHz dongle on the nRF52840 Dongle stick:

```sh
west build -p always --sysbuild -b nrf52840dongle/nrf52840 -d builds/dongle remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=dongle -DREMAPPR_FLASHMAP=nrf52840dongle \
	-Dremappr_EXTRA_DTC_OVERLAY_FILE=../../tests/rigs/dongle/nrf52840dongle.overlay
```

Every build-matrix scenario in `app/remappr/sample.yaml` is a tested example:
its `extra_args` are the `-D` options after `--`, and `required_snippets` are
the `-S` options.

## 6. Describe your own hardware

Your hardware goes into a **shield**: a directory Zephyr finds under a board
root. Keeping it in its own directory (outside this repo) means it survives
updates:

```text
my-root/
└── boards/shields/my_pad/
    ├── Kconfig.shield
    ├── Kconfig.defconfig
    └── my_pad.overlay
```

Pass the root with `-DBOARD_ROOT=$PWD/my-root` and the shield with
`-Dremappr_SHIELD=my_pad`.

`Kconfig.shield` declares the shield:

```kconfig
config SHIELD_MY_PAD
	def_bool $(shields_list_contains,my_pad)
```

`Kconfig.defconfig` turns on what the shield needs:

```kconfig
if SHIELD_MY_PAD

config INPUT
	default y

endif # SHIELD_MY_PAD
```

### A key matrix and its default keymap

`my_pad.overlay` for a 2×2 matrix on a Nucleo board. The pins are examples;
use your wiring. The matrix gives each key a position
(`REMAPPR_KB_POS_BASE + n`), the keymap places the positions in rows and gives
layer 0 its default actions (`&key <HID usage>`):

```dts
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/dt-bindings/input/keymap.h>
#include <dt-bindings/remappr/keys.h>
#include <dt-bindings/remappr/layout.h>
#include <remappr/keymap-tokens.dtsi>
#include <remappr/behavior-tokens.dtsi>

/ {
	kbd_matrix: kbd-matrix {
		compatible = "remappr,kbd-matrix";
		diode-direction = "row2col";
		row-gpios =
			<&gpioe 11 GPIO_ACTIVE_LOW>,
			<&gpioe 9 GPIO_ACTIVE_LOW>;
		col-gpios =
			<&gpiof 15 (GPIO_PULL_UP | GPIO_ACTIVE_LOW)>,
			<&gpioe 13 (GPIO_PULL_UP | GPIO_ACTIVE_LOW)>;

		keymap {
			compatible = "input-keymap";
			keymap = <
				MATRIX_KEY(0, 0, REMAPPR_KB_POS_BASE + 0) MATRIX_KEY(0, 1, REMAPPR_KB_POS_BASE + 1)
				MATRIX_KEY(1, 0, REMAPPR_KB_POS_BASE + 2) MATRIX_KEY(1, 1, REMAPPR_KB_POS_BASE + 3)
			>;
			row-size = <2>;
			col-size = <2>;
		};
	};

	remappr_keymap: remappr-keymap {
		compatible = "remappr,keymap";
		scan = <&kbd_matrix>;
		columns = <2>;
		rows = <2 2>;
		max-layers = <4>;
		placement = <
			KEY(&x 0 &y 0) KEY(&x 1 &y 0)
			KEY(&x 0 &y 1) KEY(&x 1 &y 1)
		>;
		layer_0 {
			compatible = "remappr,keymap-layer";
			index = <0>;
			actions = <
				&key 0x04 &key 0x05     /* A B */
				&key 0x06 &key 0x07     /* C D */
			>;
		};
	};
};
```

The default keymap is only the starting point: a pushed config replaces it at
run time. The keymap syntax is in the [keymap DSL](https://github.com/Remappr/firmware/blob/main/docs/protocols/keymap-dsl.md),
and every matrix property (debounce, poll period, ghost-key check) is in
`dts/bindings/input/remappr,kbd-matrix.yaml`.

### Encoders

A rotary encoder uses Zephyr's `gpio-qdec`:

```dts
/ {
	qdec_0: qdec_0 {
		compatible = "gpio-qdec";
		gpios = <&gpioa 0 (GPIO_ACTIVE_LOW | GPIO_PULL_UP)>,
			<&gpioa 1 (GPIO_ACTIVE_LOW | GPIO_PULL_UP)>;
		steps-per-period = <4>;
		zephyr,axis = <INPUT_REL_WHEEL>;
		sample-time-us = <2000>;
		idle-timeout-ms = <200>;
		idle-poll-time-us = <5000>;
	};
};
```

What it does is the config's: a keyboard, mouse or joystick can bind every encoder.
On a mouse one without a binding scrolls on its `zephyr,axis`.

### Sliders

An analog slider is a wiper on an ADC channel (`remappr,slider`). Configure
the ADC channel on the ADC node as usual, then:

```dts
/ {
	fader: fader {
		compatible = "remappr,slider";
		io-channels = <&adc1 1>;
	};
};
```

### Sensors, axes and other parts

Motion sensors (PAW3395 over SPI), joystick axes (Zephyr `analog-axis`),
LEDs and displays each have a binding in `dts/bindings/`. The parts and their
drivers are listed in [input drivers and parts](https://github.com/Remappr/firmware/blob/main/docs/firmware/drivers-and-parts.md); the
[mouse](https://github.com/Remappr/firmware/blob/main/app/remappr/src/node/mouse/README.md) and
[joystick](https://github.com/Remappr/firmware/blob/main/app/remappr/src/node/joystick/README.md) READMEs show their
hardware nodes.

### Status LED, safe-boot button and watchdog

These are controller facts. A generated shield sets them too; copy what your
controller needs:

```dts
/ {
	link_status_0 {
		compatible = "remappr,status-led";
		led = <&blue_led_1>;
		function = "link";
	};

	aliases {
		/* Held at power-on: safe mode. */
		safe-boot = &user_button;
	};
};

&iwdg {
	status = "okay";        /* the watchdog a release build needs (STM32) */
};
```

### Extra Kconfig (`.conf`)

Most options follow from the devicetree (`app/remappr/Kconfig.hw` turns on
flash, settings, input, GPIO and USB when the hardware is there). Put the rest
in a fragment, for example USB identity:

```kconfig
# my-root/my_pad.conf
CONFIG_REMAPPR_USBD_MANUFACTURER="Me"
CONFIG_REMAPPR_USBD_PRODUCT="My Pad"
```

Several fragments are separated with `;`.

### Build it

```sh
west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/my_pad remappr-firmware/app/remappr -- \
	-DFILE_SUFFIX=keyboard \
	-DBOARD_ROOT=$PWD/my-root -Dremappr_SHIELD=my_pad \
	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q \
	-Dremappr_EXTRA_CONF_FILE=$PWD/my-root/my_pad.conf
```

For a quick one-off you can pass an overlay straight to the app with
`-Dremappr_EXTRA_DTC_OVERLAY_FILE=<file>` (as the coprocessor example above
does), but a shield is the better home for a device: a shield composes with
snippets and with other shields, and it is what board-gen produces, so moving
to JSON later changes nothing in the build.

## 7. Release builds

A plain build is a **dev build**: any host can rewrite the config, the
watchdog is off and the dev signing key is used. For a device you ship, add
`-S remappr-release` (last) and your own MCUboot signing key.

1. Make a key once, outside this repo, of the type the board's MCUboot uses
   (ECDSA P-256 on the STM32U5 and nRF54LM20 boards):

   ```sh
   python3 bootloader/mcuboot/scripts/imgtool.py keygen -t ecdsa-p256 -k ~/keys/remappr-u5.pem
   ```

2. Build with the snippet and the key's absolute path (the `\"` quoting is
   needed: the value is a Kconfig string):

   ```sh
   west build -p always --sysbuild -b nucleo_u5a5zj_q -d builds/proto_u5a5_rel remappr-firmware/app/remappr \
   	-S remappr-release -- \
   	-DFILE_SUFFIX=keyboard -Dremappr_SHIELD=remappr_proto_matrix_u5a5 \
   	-DREMAPPR_FLASHMAP=nucleo_u5a5zj_q \
   	-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"$HOME/keys/remappr-u5.pem\"
   ```

The build stops if the key is missing, inside this repo or one of MCUboot's
published keys, if the watchdog is off, if a shell is on, or if control auth
is off in an image that wires it. The full list is in
[release builds](Release-Builds).

## Useful sysbuild options

| Option | Effect |
| --- | --- |
| `-DSB_CONFIG_REMAPPR_MCUBOOT=n` | Build the app alone, with no MCUboot (a vendor bootloader stays first, or a bench build) |
| `-DSB_CONFIG_REMAPPR_MCUBOOT_DFU_USB=y` | MCUboot gets its own USB DFU mode (`1209:0005`), for chips with no ROM USB bootloader; costs about 25 KB |
| `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"/abs/key.pem\"` | Sign with your own key (release builds) |
| `-DSB_EXTRA_CONF_FILE=/abs/release.conf` | A sysbuild fragment, for example holding the key path |

## Next steps

- Flash the image and push a config:
  [Flashing and configuration](Flashing-and-Configuration).
- Run the unit tests: [building and testing](https://github.com/Remappr/firmware/blob/main/docs/firmware/building-and-testing.md#unit-tests).
