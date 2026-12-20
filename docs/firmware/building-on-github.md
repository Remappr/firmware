<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Building on GitHub

Build the firmware for your own device on GitHub Actions, with no toolchain on
your machine. Your repo holds one `device.json`; every push builds it and
leaves a zip to download.

The quickest start is the template repo,
[Remappr/device-template](https://github.com/Remappr/device-template): click
**Use this template**, edit `device.json`, push. This page explains what the
build does and how to change it.

## Your repo

Your repo holds one of two things. Your workflow says which with `mode`; the
build never guesses from the files.

| `mode` | Your repo holds | Who writes the devicetree |
|---|---|---|
| `json` (default) | `device.json` | board-gen, during the build |
| `bundle` | `build.json` beside `boards/shields/<shield>/` (overlay, Kconfig, memory map) | You. For hardware `device.json` cannot describe yet |

The repo holds no firmware source, no `west.yml` and no keymap. The keymap is
the runtime config you set in the Remappr app after flashing.

## The workflow

`.github/workflows/build.yml` in your repo:

```yaml
name: Build
on: [push, pull_request, workflow_dispatch]
jobs:
  build:
    uses: Remappr/firmware/.github/workflows/build-user-config.yml@main
    with:
      mode: json
      path: device.json
```

| Input | Meaning | Default |
|---|---|---|
| `mode` | `json` or `bundle` | required |
| `path` | `json`: the `device.json` file. `bundle`: the folder holding `build.json`. Relative to the repo root | required |
| `firmware_ref` | The firmware branch, tag or commit to build. A called workflow cannot read its own ref, so set it whenever the ref after `@` is not `main` | `main` |
| `release` | Release build: adds the `remappr-release` snippet (watchdog on, no shell, control auth on). Its checks refuse MCUboot's published dev key, so a device with MCUboot also needs the `signing_key` secret | `false` |

A release build of a device with MCUboot signs with your own key. Store the PEM
text as a repository secret and pass it on:

```yaml
    uses: Remappr/firmware/.github/workflows/build-user-config.yml@main
    with:
      mode: json
      path: device.json
      release: true
    secrets:
      signing_key: ${{ secrets.MCUBOOT_KEY }}
```

The key is written outside the artifact and never uploaded. The artifact name
ends in `-release`.

To build another firmware version, change both:

```yaml
    uses: Remappr/firmware/.github/workflows/build-user-config.yml@v1.2.0
    with:
      mode: json
      path: device.json
      firmware_ref: v1.2.0
```

To build against two firmware versions in one run (say `main` and `dev`), call
the workflow from two jobs, each with its own `@ref` and `firmware_ref`:

```yaml
jobs:
  build:
    uses: Remappr/firmware/.github/workflows/build-user-config.yml@main
    with:
      mode: json
      path: device.json
  build-dev:
    uses: Remappr/firmware/.github/workflows/build-user-config.yml@dev
    with:
      mode: json
      path: device.json
      firmware_ref: dev
```

## What a run does

1. Checks `mode` against `path`. A folder given for `json`, or a file for
   `bundle`, fails at once and names the other mode.
2. `json` only: runs board-gen on `device.json`. Board-gen is also the schema
   check: a bad file fails in seconds, before the toolchain is installed, and
   the error shows on the file in the run's annotations. The board-gen version
   is pinned per firmware version (`tools/ci/board-gen.ref`), so the two always
   agree on `build.json`.
3. Checks that `build.json` is format 1.
4. Installs west, the firmware's modules and the Zephyr SDK (cached).
5. Builds every image in `build.json` (`tools/recipe/build_from_json.py`), with
   ccache kept between runs.
6. Packs the update package and checks it (`tools/fwpkg/fwpkg.py`).
7. Uploads the zip and writes a summary: each image's ROM and RAM, and how to
   flash.

A run with no caches takes about three and a half minutes. A second push to the
same branch cancels the run still going.

## The zip

The artifact is named `firmware-<device>-<firmware version>`, plus
`-fw-<ref>` when `firmware_ref` is not `main` (a `/` in the ref becomes `-`):

| File | Use |
|---|---|
| `<image>.uf2` | UF2 boards (Pro Micro, nice!nano...): double-tap reset, copy the file to the drive that appears. Only when the board makes one. |
| `<image>.hex` | A blank chip, with a debug probe. MCUboot and the app together when the image has MCUboot. |
| `<device>-*.remappr-fw` | Update package: install it from the Remappr app on a device already running Remappr. |
| `bundle/` | The bundle that was built: board-gen's output, or yours. |
| `device.json` | The input, as built (`json` mode). |
| `build-info.json` | Mode, firmware ref, commit and version, board-gen ref, your repo and commit, date. |
| `SHA256SUMS` | Checksums of every file above. |

Attach the zip to a bug report: it says exactly what was built.

Artifacts expire after 90 days and need a GitHub login to download.

## Signing

Builds are signed with the firmware's development keys (`keys/dev/`). A device
whose bootloader trusts the development key takes the update package; anyone
can make such a build. Release keys come with the release flow.

## Your own job

The reusable workflow is thin on purpose: every step calls a tool from the
firmware repo. If your case does not fit, write your own job from the same
calls:

```sh
remappr-board-gen device.json --out bundle          # json mode only
python3 remappr-firmware/tools/recipe/build_from_json.py bundle --out build --run
python3 remappr-firmware/tools/fwpkg/fwpkg.py pack build pkg
python3 remappr-firmware/tools/fwpkg/fwpkg.py verify pkg/*.remappr-fw
```

`.github/actions/west-setup` (in the firmware repo) installs the toolchain for
them; it expects the firmware checked out at `./remappr-firmware`.

## Troubleshooting

| Message | Cause and fix |
|---|---|
| `mode json needs path to be a device.json file` | `path` is a folder: use `mode: bundle`, or point `path` at the file. |
| `mode bundle needs path to be a folder holding build.json` | `path` is a file: use `mode: json`, or point `path` at the bundle folder. |
| An annotation on `device.json` listing fields | board-gen rejected the file. Each line names the field and what it expects. |
| `build.json format N; firmware ... reads format 1` | The bundle was written by a newer board-gen than this firmware reads. Build a newer `firmware_ref`, or regenerate the bundle. |
| A workflow-file error naming `build-user-config.yml` | The ref after `@` has no such workflow. Use `@main` or a newer tag. |

## See also

- [Building with JSON](building-with-json.md): the same build on your own machine.
- [Building without JSON](building-without-json.md): a hand-written shield.
