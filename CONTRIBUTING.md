<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Contributing to remappr-firmware

This repo is a Zephyr (NCS) module. It is organised in **three tiers**; respecting
the tier boundaries is the single most important rule here, because it is what keeps
the core unit-testable on `native_sim` without hardware.

## The three tiers

| Tier | Path | Rule |
| --- | --- | --- |
| **Pure logic** | `lib/` | Plain C. **No Zephyr API, no devicetree, no RTOS calls, no `malloc`.** Time/flash/RNG are *injected* by the caller. Every module ships a `native_sim` twister suite. |
| **Glue / services** | `subsys/remappr/` | The *only* tier that may touch Zephyr (`k_*`, `LOG_*`, devicetree, drivers, USB/BLE). Thin: drive a pure `lib/` core onto real hardware. |
| **Images** | `app/` | Thin entry points. Select subsystems via `prj.conf`; wire as little logic as possible. |

Public APIs live in `include/remappr/<module>.h` (flat — do not nest by domain).

## Workflow for a change

1. **Logic first, in `lib/`.** Write the pure core + its `tests/<module>/` suite and
   get it green on `native_sim` *before* writing any `subsys/` glue.
2. **Glue second, in `subsys/remappr/`.** Bind the core to hardware.
3. **Adopt in `app/` last**, and never break an existing app: gate new boot paths behind
   an opt-in and migrate one app at a time.
4. **Keep config-blob changes additive.** Never alter `remappr_blob_validate()` output for
   existing inputs; new TLV tables use the "skip unknown table id" rule so old configs and
   golden fixtures keep passing.

## Building and testing

`west` and `twister` are not on `PATH`; activate the workspace venv and export
`ZEPHYR_BASE` first:

```sh
cd /home/wolffyx/Projects/remappr-ws
source .venv/bin/activate
export ZEPHYR_BASE=$PWD/zephyr
```

```sh
# Unit tests (all suites, native_sim)
west twister -T remappr-firmware/tests -p native_sim --inline-logs

# Build an app image
west build -p always -b native_sim remappr-firmware/app/remappr -d /tmp/kn -- -DFILE_SUFFIX=keyboard
```

`tools/dev/twister.sh [tests/<suite> ...]` does the venv/`ZEPHYR_BASE` setup itself.
It also leaves the machine usable. It runs half as many jobs as there are CPU
threads, compiles one file at a time per build, and runs at low CPU and I/O
priority. On 32 threads the full suite takes about 90 s with the CPU about 60 %
busy. `REMAPPR_TWISTER_JOBS=8` is lighter (about 35 %, 140 s); `-- -j N` overrides
the job count for one run.
For CLion or any CMake-aware editor, each app ships `CMakePresets.json`; see
[`docs/dev/ide-clion.md`](docs/dev/ide-clion.md).

**Gate before opening a PR:** all twister suites green on `native_sim`, and the apps you
touched still build for their boards. See `docs/standards/` for full conventions.

## Coding style

- Style is **Zephyr/Linux-kernel**: tabs (8-wide), Linux brace style, 100-column limit,
  pointer-binds-to-name. It is encoded in `.clang-format` / `.editorconfig`.
- **Do not run a tree-wide reformat.** Format only the lines you change:
  `git clang-format` (or `clang-format -i` on your new files).
- Naming: descriptive identifiers, `remappr_`-prefixed public symbols. Long names are
  free in C — see `docs/standards/coding-standard.md` for why and for the one caveat
  (string literals).
- Error handling: return `0` / negative result-enum; never `errno` globals. See
  `docs/standards/error-handling.md`.
- New runtime modules implement the module contract in `docs/standards/module-contract.md`.

## Commits

Conventional Commits, already the house style:

```
feat(scope): short imperative summary
fix(scope): ...
docs(scope): ...
```

Scope is the module/area (`behavior`, `config_blob`, `node_bus`, `rgb_led`, …). Keep the
subject ≤ ~50 chars; add a body only when the *why* isn't obvious from the diff.

Release notes and the version come from these subjects (release-please): `feat` →
minor, `fix` → patch while 0.x. Once the release flow is on, PRs go into **`dev`**,
not `main`, and a PR `dev` → `main` is a release; until then, into `main`. See
[RELEASING.md](RELEASING.md).

## License

Remappr Firmware is licensed under `GPL-3.0-or-later WITH GPL-3.0-linking-exception`
(see [LICENSE](LICENSE) and [LICENSE-EXCEPTION](LICENSE-EXCEPTION)).

While the firmware is in beta, external pull requests are not yet accepted.
Once external contributions open, a Contributor License Agreement (CLA) will be
required before merge so the project can maintain the linking exception and
offer commercial licensing in the future.
