# Working in CLion (and other CMake IDEs)

The repo root is a **Zephyr module**, not a CMake project: its `CMakeLists.txt`
only adds `lib/`, `subsys/` and `drivers/` to whichever application is being
built. An IDE therefore has to load one of the **apps** (`app/<name>/`) as the
CMake project, while still showing the whole repo as the source tree. Each app
ships a `CMakePresets.json` for exactly that.

## One-time setup

The presets assume the west workspace layout from `west.yml`:

```
<ws>/.venv               Python venv with west + Zephyr's requirements
<ws>/zephyr              ZEPHYR_BASE
<ws>/remappr-firmware    this repo
```

They pass `ZEPHYR_BASE` and the venv's `python3` to CMake themselves, so CLion
does **not** need to be started from an activated shell. The Zephyr SDK is found
through the CMake package registry (`~/.cmake/packages/Zephyr-sdk`, written by the
SDK's `setup.sh`). If your paths differ, add a git-ignored
`app/<name>/CMakeUserPresets.json` that inherits a preset and overrides
`ZEPHYR_BASE` / `Python3_EXECUTABLE`.

## Opening the project in CLion

1. **File → Open** the repo root (`remappr-firmware/`).
2. If CLion has no CMake project yet, open `app/remappr/CMakeLists.txt` and
   choose **Load CMake Project**. If it already loaded a different directory,
   use **Tools → CMake → Change Project Root** and pick `app/remappr`
   (or another app). The repo root stays the content root, so `lib/`, `subsys/`,
   `include/` and `tests/` are all browsable.
3. **Settings → Build, Execution, Deployment → CMake**: enable the presets you
   want (e.g. `kbd-native_sim`, `kbd-u5a5-bench14`) and disable CLion's default
   `Debug` profile — it has no `BOARD` and fails to configure.
4. Mark `build*/`, `build-ide/` and `twister-out*/` as **Excluded** (right-click
   → Mark Directory as → Excluded). Generated trees there otherwise get indexed.

Code insight follows the selected preset: a file is fully resolved only if that
preset compiles it (Kconfig/devicetree decide). Switch presets — or project root —
to work on radio, dongle or coprocessor code.

CLion's *West* project mode (**Convert to West Project**) also works on an app
directory, but it ignores CMake presets; the presets route is the one that is
checked in and verified.

## Presets

| App | Preset | Board / extras |
| --- | --- | --- |
| remappr | `kbd-native_sim` (preset `keyboard`) | host build — run and debug in CLion |
| | `kbd-u5a5-bench14` | `nucleo_u5a5zj_q` + `remappr_bench14` shield |
| | `kbd-u5a5-radio-spi` | `nucleo_u5a5zj_q` + matrix + `remappr-radio-spi` snippet |
| | `kbd-52840-radio` | `nrf52840dk` + matrix + snippet `remappr-radio-local` |
| remappr | `dongle-native_sim`, `dongle-52840dongle`, `dongle-52840dk` | preset `dongle` |
| remappr | `coproc-52840dk` | preset `coproc` (`FILE_SUFFIX`) |
| remappr | `mouse-native_sim`, `mouse-52840-radio` | preset `mouse` |
| remappr | `joystick-native_sim`, `joystick-52840`, `joystick-52840-radio` | preset `joystick` |
| sim (cluster simulator) | `sim-native_sim-main`, `sim-native_sim-node`, `sim-52840-ui` | |

Build output goes to `build-ide/<app>/<preset>/` (git-ignored). These are
**app-only** builds (no sysbuild, so no MCUboot image and no signing): right for
editing, compiling and native_sim debugging. Images you flash still come from
`west build` (see `CONTRIBUTING.md`), which runs sysbuild.

From a terminal the same presets work without an IDE:

```sh
cd app/remappr
cmake --preset kbd-native_sim && cmake --build --preset kbd-native_sim
```

## Run configurations (`.run/`)

- **native_sim: \<app\> (zephyr.exe)** — builds the `native_runner_executable`
  target of the active preset and runs `zephyr/zephyr.exe`. Use the Debug button
  for breakpoints in firmware code on the host. Requires a `*-native_sim` preset
  and the matching app as the project root.
- **twister: all suites (native_sim)** / **twister: one suite** — run
  `tools/dev/twister.sh`, which sets up the venv and `ZEPHYR_BASE` itself. "One
  suite" prompts for a path such as `tests/behavior`.

`tools/dev/twister.sh` needs `cmake` on `PATH`. CLion bundles its own CMake but
does not export it to shells; install a system CMake or `pip install cmake` into
the workspace venv.

## clangd

`.clangd` at the repo root points clangd at
`build-ide/remappr/kbd-native_sim/compile_commands.json`. Configure that
preset once and clangd-based editors resolve Zephyr headers and Kconfig macros.
