<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Building and testing

## Workspace

This repo is the west manifest of its workspace. It pins the nRF Connect SDK
(Nordic's Zephyr distribution) and the `remappr_boards` catalog module
(`modules/remappr-boards`):

```sh
mkdir remappr-ws && cd remappr-ws
git clone <this repo> remappr-firmware
west init -l remappr-firmware && west update
python3 -m venv .venv && source .venv/bin/activate
pip install -r zephyr/scripts/requirements.txt
export ZEPHYR_BASE=$PWD/zephyr
```

You also need a Zephyr SDK toolchain for your target. Editor setup (CMake
presets) is in [CLion / CMake presets](../dev/ide-clion.md).

## Building an image

There are two ways to build, and both produce the same firmware:

- [Building with JSON](building-with-json.md): a device described in JSON
  (a catalog device or your own), turned into a bundle by board-gen and built
  with `tools/recipe/build_from_json.py`.
- [Building without JSON](building-without-json.md): plain `west build` with
  the options below, and a hand-written shield for new hardware.

Every image comes from `app/remappr`; the preset picks which one:

```sh
west build -p always -b <board> --sysbuild remappr-firmware/app/remappr \
	[-S <snippet> ...] -- -DFILE_SUFFIX=<preset> \
	[-Dremappr_SHIELD=<shield>] [-DREMAPPR_FLASHMAP=<controller>[:<map>]]
```

- **Board**: any Zephyr board with the peripherals the image needs. Files in
  `app/remappr/boards/` hold controller facts only and always carry a preset
  suffix (`<board>_<preset>.overlay` / `.conf`).
- **Preset**: `keyboard`, `mouse`, `joystick`, `dongle`, `coproc` or `sim`
  (see the [overview](overview.md#one-app-many-presets)).
- **Shield**: the device itself (keys, LEDs, sensors) in devicetree. The
  catalog's board-gen shields come from `modules/remappr-boards`.
- **Memory map**: `-DREMAPPR_FLASHMAP` names the partitions MCUboot and the
  app share. Without it the board's own map is used.
- **Image-scoped options**: sysbuild names the app image `remappr`, so pass
  them as `-Dremappr_<VAR>` (for example
  `-Dremappr_SNIPPET=remappr-radio-local` for on-chip 2.4 GHz).

**Snippets** add transports and roles:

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
| `remappr-onboard-btn` | A development board's user button as an extra bench input after the shield's keys |
| `remappr-release` | Release profile: control auth and watchdog on, dev conveniences off, your signing key |

A device described in JSON can be built in one step: board-gen turns it into a
bundle, and `tools/recipe/build_from_json.py` builds every image in it
([building with JSON](building-with-json.md)).

```sh
python3 remappr-firmware/tools/recipe/build_from_json.py <bundle or build.json> \
	--out builds/<name> --run
```

Per-image examples are in each `app/remappr/src/*/README.md`. Release builds
and signing keys: [release builds](../dev/release-builds.md).

## Unit tests

Every `lib/` and `subsys/` module has a `native_sim` twister suite in `tests/`.
Run them with the wrapper, which sets up the venv and `ZEPHYR_BASE` and keeps
the machine responsive (half the CPU threads, low priority):

```sh
remappr-firmware/tools/dev/twister.sh                      # every suite
remappr-firmware/tools/dev/twister.sh tests/behavior       # one suite
remappr-firmware/tools/dev/twister.sh tests/crc -- -v      # extra twister args after --
```

`REMAPPR_TWISTER_JOBS=N` sets the number of concurrent builds. The hardware
build matrix (every board, shield and snippet scenario in
`app/remappr/sample.yaml`) is a build-only twister run over `app/`:

```sh
west twister -T remappr-firmware/app --all --build-only
```

CI also checks image size against `tools/ci/size_budget.json` and that symbols
for unconfigured features are absent (`tools/ci/symbol_absence.py`).

## The gate before a push

`tools/dev/gate.sh` runs one stage for the checkout or worktree it lies in and
exits 0 only if everything passed:

```sh
tools/dev/gate.sh nat tests/cluster tests/node_bus   # suites the change can reach
tools/dev/gate.sh san tests/cluster                  # the same under ASan + UBSan
tools/dev/gate.sh hw                                 # every image, size budget, symbols
tools/dev/gate.sh hw -- -s app.remappr.keyboard.nrf52840dk   # some images
```

CI runs all suites, plain and sanitized, on every PR, so locally only the ones
the change can reach are needed. The hardware images are not built on a PR: run
`hw` when the change can reach one.

All checkouts of a workspace share one build lock. A call that has to wait says
what it waits for, so start it in the background. It then uses the CPU threads
that are free, less four: two for you and two for a small job. It uses at least
a quarter of all threads, at the lowest priority. A small job, one
for which twister selects at most 8 configurations, does not wait for the build
that has the lock: it runs beside it with 2 jobs. A second small job waits for
the first. The compiler cache in `<ws>/.ccache` is shared between worktrees.

Results are in `<ws>/testBuilds/gate/<checkout>_<stage>`, or
`<checkout>_<stage>_small` for a job that ran beside another; earlier ones are
renamed to `.1`, `.2` and so on, never deleted (twister stops at 99).

## Cluster simulator

`tools/cluster_sim` runs several `sim` preset nodes on `native_sim`, joins
their node-bus ports through host PTYs according to a topology file, and can
add latency, drop bytes or cut links. It exercises joining, framing,
forwarding, config sync and failover without hardware:

```sh
remappr-firmware/tools/cluster_sim/run.sh                  # two-node scenario
remappr-firmware/tools/cluster_sim/run.sh \
	remappr-firmware/tools/cluster_sim/scenarios/three_node_failover.json
```

It exits 0 when the scenario's success marker appears, so it also runs in CI.
See [its README](../../tools/cluster_sim/README.md).

## Talking to a device

`tools/control_cli/control_cli.py` is the reference host client for the
control plane. It finds devices on their vendor HID interface (hidraw on
Linux, hidapi elsewhere), and routes a command to the right device: dongle
verbs and any `--short-id` target go through the dongle relay.

```sh
cd remappr-firmware/tools/control_cli
python3 control_cli.py info          # device info, role and personality
python3 control_cli.py manifest      # namespaces and verbs the device serves
python3 control_cli.py push cfg.rmbc # stage, validate and commit a config
python3 control_cli.py pull cur.rmbc # read the active config
python3 control_cli.py diag          # diagnostics frame
```

Add `--seal` when control auth is on. Requirements, udev rules and the full
command list are in [its README](../../tools/control_cli/README.md).
Hardware-in-the-loop procedures are in [`docs/hil/`](../hil/).
