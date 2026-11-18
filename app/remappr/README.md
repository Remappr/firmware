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

The other images still build from their own app directories until their
presets land (D2).

```sh
west build -p always -b nrf52840dk/nrf52840 --sysbuild remappr-firmware/app/remappr -- -DFILE_SUFFIX=coproc
```

Every file in `boards/` carries a preset suffix: an unsuffixed board file would
be picked by every preset that has none of its own.
