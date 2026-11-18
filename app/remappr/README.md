<!-- SPDX-License-Identifier: Apache-2.0 -->
# remappr

One app for every Remappr image ([universal device model](../../docs/universal-device-model.md) §3).
A **preset** picks the image: pass `-DFILE_SUFFIX=<preset>` and Zephyr takes
`prj_<preset>.conf`, `boards/<board>_<preset>.overlay` / `.conf` and
`sysbuild_<preset>.conf` instead of the unsuffixed files. The preset's conf sets
`CONFIG_REMAPPR_IMAGE_<...>`, which picks the image's sources (`src/<image>/`)
and options. Sysbuild names the image `remappr`, so image-scoped arguments are
`-Dremappr_<VAR>` (for example `-Dremappr_EXTRA_CONF_FILE=...`).

| Preset | Image | Sources | Notes |
| --- | --- | --- | --- |
| `coproc` | [radio coprocessor](src/coproc/README.md) | `src/coproc/` | |
| `dongle` | [2.4 GHz dongle](src/dongle/README.md) | `src/dongle/` | partition maps `pm_static_<board>_dongle.yml` |
| `mouse` | [mouse](src/mouse/README.md) | `src/mouse/` | 2.4 GHz: `-Dremappr_EXTRA_CONF_FILE=radio_local_mouse.conf` |
| `joystick` | [joystick](src/joystick/README.md) | `src/joystick/` | 2.4 GHz: `-Dremappr_EXTRA_CONF_FILE=radio_local_joystick.conf` |
| `keyboard` | [keyboard](src/keyboard/README.md) | `src/keyboard/` | 2.4 GHz: `radio_local_keyboard.conf`; election: `election_keyboard.conf`; MCUboot on lm20 / U575 / U5A5 (`sysbuild_keyboard.conf` turns on `SB_CONFIG_REMAPPR_MCUBOOT`; boards in `Kconfig.sysbuild`; flash map in `sysbuild/`) |
| `sim` | [cluster simulator node](src/sim/README.md) | `src/sim/` | test harness for `tools/cluster_sim`; role fragments `main_sim.conf`, `election_sim.conf`, `config_sync_sim.conf`; demo services `rgb_sim.conf`, `haptic_sim.conf`, `oled_sim.conf` |

The mouse, joystick and keyboard sources merge into one `src/node/` runtime
later in D2.

```sh
west build -p always -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc
```

Every file in `boards/` carries a preset suffix: an unsuffixed board file would
be picked by every preset that has none of its own.
