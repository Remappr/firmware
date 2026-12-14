<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Remappr coding standard

This codifies the de-facto style already in the tree. It is descriptive, not a new
regime — most of it is "keep doing what the existing modules do".

## 1. Tier rules (the important one)

See [CONTRIBUTING.md](../../CONTRIBUTING.md). In short:

- `lib/` is **pure C**: no Zephyr/devicetree/RTOS, no heap, injected time. Unit-tested on
  `native_sim`.
- `subsys/remappr/` is the only tier allowed to call Zephyr APIs.
- `app/` images stay thin.

A public header lives next to the module that implements it, in
`<module>/include/remappr/<name>.h` (e.g. `lib/radio_link/include/remappr/radio_link.h`;
`lib/ui/feedback/rgb/` exports `lib/ui/include/remappr/rgb.h`). Headers shared by several
modules with no single owner (wire constants, byte order, role) stay in `include/remappr/`.
The root `CMakeLists.txt` puts every module's `include/` on the path, so every header is
included as `#include <remappr/<name>.h>` wherever it lives, and moving a header never
touches its users. Names are one flat namespace: configure fails on two headers with the
same name.

## 2. Formatting

Zephyr/Linux-kernel style, encoded in `.clang-format`:

- Tabs for indentation, **8-wide**; spaces only for continuation alignment.
- Linux brace style: function opening brace on its own line; `if`/`for`/`while`/`switch`
  brace on the same line.
- 100-column limit. Continuation indent is 8.
- Pointer binds to the name: `struct remappr_engine *engine`.
- One SPDX line per source file: `SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception`.

Format only changed lines (`git clang-format`). **No tree-wide reformats.**

## 3. Naming

- Public symbols (functions, types, macros, enums) are **`remappr_`-prefixed**:
  `remappr_engine_post()`, `struct remappr_keymap`, `REMAPPR_MOD_LCTRL`.
- Macros and enum constants are `UPPER_SNAKE`; functions, variables and struct fields are
  `lower_snake`.
- Units belong in the name: `tapping_term_ms`, `time_us`, `body_len`.
- File-local helpers are `static` and may drop the prefix (`emit()`, `output_usage()`).
- **Use descriptive identifiers.** Do not abbreviate to save space — see §4.

## 4. Identifier length has zero firmware cost — use real names

A recurring worry is that long variable names bloat the firmware. **In C they do not.**

- Identifiers for locals, parameters, struct fields, functions and types are a
  *compile-time-only* artifact. The compiler resolves each to a register, a stack offset,
  or a fixed code/data address. **The name itself is never emitted into `.text`,
  `.rodata`, `.data`, or `.bss`.** `t` and `tapping_term_ms` produce byte-for-byte
  identical machine code and the identical flash/RAM footprint. C has no runtime name
  lookup (no reflection), so there is also **zero speed cost**.
- The symbol names that *do* exist — the ELF symbol table (`.symtab`) and `.debug_*`
  sections — are not part of the flashed image. The loadable `.bin`/`.hex` contains only
  loadable sections, and release builds (`CONFIG_DEBUG=n`, stripped) drop the rest.

### The one real caveat: string literals, not identifiers

What *does* cost flash is the **content of string literals** that land in `.rodata`:

- `LOG_INF("...")` / `LOG_ERR("...")` format strings.
- `__func__` (the compiler materialises the function name as a string where used).
- `__ASSERT(cond, "message")` messages.

These often *contain* identifier-like text, which is the source of the confusion — but the
cost is the string, not the variable name. Mitigations (already partly in use):

- The tree uses `CONFIG_LOG_MODE_DEFERRED`; for size-critical images enable Zephyr's
  logging **dictionary mode** so format strings are not stored verbatim on the device.
- Gate verbose/assert strings behind log level and `__ASSERT_ON`; release builds drop them.
- Prefer concise log messages; do not pad them just because the variable is well-named.

**Conclusion:** name things clearly and fully. Budget the *text inside log/assert strings*,
never the length of your variables.

## 5. Includes

Order (matches `.clang-format` `IncludeCategories`): local `"..."` headers, then C stdlib
`<...>`, then `<zephyr/...>`, then everything else. Keep `lib/` includes limited to the
public `remappr/` header and the C standard library.

## 6. Gating (Kconfig / CMake)

- Every module has a `Kconfig` (`depends on REMAPPR`) and a `CMakeLists.txt`.
- Wire modules with `add_subdirectory_ifdef(CONFIG_REMAPPR_<MODULE> <dir>)`; compile
  optional sources with `zephyr_library_sources_ifdef`.
- Kconfig symbol names are an ABI for `prj.conf` files — **do not rename a `CONFIG_REMAPPR_*`
  symbol** when moving a module's directory. Update the `rsource`/`add_subdirectory` *path*
  only.
- Per-subsystem logging: `module = REMAPPR_<NAME>` +
  `source "subsys/logging/Kconfig.template.log_config"`.

## 7. Comments

- File header comment states what the module is and cites its plan section (e.g. "§28").
- Public API is documented in the header; the `.c` explains *why*, not *what*.
