<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Remappr error-handling convention

This codifies the pattern already used across `lib/` (e.g. `enum remappr_config_result`,
`enum remappr_radio_proto_err`).

## Return values

- Functions that can fail return `int`: **`0` on success, a negative value on error.**
  Never set a global `errno`.
- Each module defines a result enum where `OK = 0` and every failure is a distinct
  **negative** constant with a trailing comment. Example
  (`lib/config_blob/include/remappr/config_blob.h`):

  ```c
  enum remappr_config_result {
          REMAPPR_CONFIG_OK              = 0,
          REMAPPR_CONFIG_ERR_TRUNCATED   = -1, /* buffer shorter than framing says */
          REMAPPR_CONFIG_ERR_MAGIC       = -2,
          /* ... */
          REMAPPR_CONFIG_ERR_BOUNDS      = -8, /* a field/count exceeds a pool/limit */
          REMAPPR_CONFIG_ERR_REFERENCE   = -9, /* an index points outside its table */
  };
  ```

- **Extending an enum is additive only.** Append new constants with the next negative
  value (the caps/resource-budget work adds `…_ERR_CAPABILITY = -10`,
  `…_ERR_BUDGET = -11`). Never renumber existing constants — tests and the host app match
  on the numeric value.
- Out-parameters are filled only on success (or documented otherwise). Pure functions take
  their dependencies (time, buffers, capacities) as parameters — they do not read globals.

## Validation is fail-closed; runtime is fail-safe

- **Config/parse paths fail closed:** reject the whole input on any error (truncation,
  bad CRC, out-of-bounds index, missing capability, over-budget). A rejected config must
  never be partially applied. Bad config falls back to safe mode (see the safe-mode
  module), it does not brick the device.
- **Real-time paths fail safe / fail-open where dropping is worse than degrading:** e.g.
  the behavior engine force-resolves a pending tap-hold as a tap on pool exhaustion rather
  than dropping the key; the dongle synthesises all-keys-up on radio silence. Document the
  policy at the call site.

## Pointers and bounds

- Public entry points null-check pointer parameters that the contract allows to be
  invalid; internal `static` helpers may assume validated inputs (state the assumption).
- Parsers are bounds-checked against the input length on **every** field read; never cast a
  buffer to a packed struct — use the alignment-safe LE helpers. Wire parsers are fuzzed on
  `native_sim`; keep them that way.

## Logging vs returning

- A function reports failure by its **return value**, not by logging. The `subsys/` caller
  decides whether to `LOG_*`. Pure `lib/` code does not log.
- When glue logs an error, log the numeric code and enough context to locate it; keep the
  message short (see the string-literal cost note in
  [coding-standard.md](coding-standard.md) §4).
