# Diagnostics surface (§20, Phase H)

The device exposes the system state the universal-modular spine resolves at boot
over the **existing control protocol** (§18), not a new transport. One read-only
command, `GET_DIAGNOSTICS` (0x50), returns a fixed-length snapshot the host
decodes with `remappr_diagnostics_decode()`.

It is the cheap, high-value capstone of the spine: it consumes outputs the
earlier phases already produce, so reading it back validates the whole chain
end-to-end — you can *see* the personality, modules, and budget the device chose.

## Layering

| Layer | Unit | Build symbol |
|-------|------|--------------|
| Pure codec | `lib/diagnostics` (`remappr_diagnostics_{encode,decode}`) | `CONFIG_REMAPPR_DIAGNOSTICS` |
| Device glue (reads live values) | `subsys/remappr/diagnostics` (`remappr_diagnostics_collect`) | `CONFIG_REMAPPR_DIAGNOSTICS_SVC` (selects the codec) |
| Transport command | `GET_DIAGNOSTICS` + diag-source seam in `subsys/remappr/control` | `CONFIG_REMAPPR_DIAGNOSTICS` (gated, additive) |
| App opt-in | `keyboard_node` wires `remappr_diagnostics_collect` as the control diag source; the device-config service does the same for the mouse and the dongle | `CONFIG_REMAPPR_DIAGNOSTICS_SVC` (implied by `CONFIG_REMAPPR_DEVICE_CONFIG`) |

The codec is pure C (no Zephyr), unit-tested on native_sim; the command path is
exercised end-to-end with a fake source in `tests/control`; the live reads are
covered in `tests/diagnostics_collect`. Everything is gated, so a build that
does not opt in is **byte-identical** to before. The device-config service
implies the glue, so the mouse and the dongle answer by default.

## Wire frame

Fixed-length, little-endian, led by a version byte so it round-trips through one
64-byte control HID report (56-byte payload ≤ the 58-byte response budget) and
can grow additively behind a version bump. Frame version 2 (`4e13d22`) appended
link state, battery and uptime; a 49-byte v1 frame still decodes with those
fields zero.

```
off  size  field            notes
 0    1    frame_version    REMAPPR_DIAG_FRAME_VERSION (2)
 1    1    role             enum remappr_role (raw)
 2    1    personality      enum remappr_personality (raw)
 3    1    flags            enum remappr_diag_flag bitmask (see below)
 4    2    boot_attempts    safe-mode boots since the last mark_good
 6    4    reset_cause      hwinfo RESET_* bitmask
10    4    config_version   active blob config_version
14    1    module_count     registered modules
15    4    enabled_modules  resolved module request mask
19    2    stack_min_free   bytes free in the watched thread's stack
21   28    pools[7]         each: u16 used, u16 capacity (enum remappr_diag_pool order)
49    1    ext_flags        link / battery / uptime valid bits                [v2]
50    1    link_state       enum remappr_diag_link                            [v2]
51    1    battery_soc      0..100                                            [v2]
52    4    uptime_s         seconds since boot                                [v2]
56        == REMAPPR_DIAG_WIRE_LEN (v1 frames: 49 == REMAPPR_DIAG_WIRE_LEN_V1)
```

`flags` bits: `SAFE_MODE`, `CONFIG_PRESENT`, `CONFIG_VALID`, `ROLE_FALLBACK`,
`BUDGET_OK`, `BUDGET_VALID`, `RESET_CAUSE_VALID`, `STACK_VALID`.

## Sources (all optional)

`remappr_diagnostics_collect()` reads a `struct remappr_diag_sources`; a NULL
member (or an unbuilt kernel feature) leaves the field zero with its `*_valid`
flag clear, rather than failing the call:

- **role / personality / config flags** — from the captured `remappr_boot_state`
  (`remappr_boot_run`'s out-state). Without the boot path these stay zero.
- **boot_attempts** — `remappr_safe_mode_load()` over the safe-mode backend (§G).
- **config_version** — the active blob header from the config store.
- **module_count** — the link-time module registry (`CONFIG_REMAPPR_MODULE_MGR`).
- **reset_cause** — `hwinfo_get_reset_cause()` (`CONFIG_HWINFO`). A watchdog reset
  is `RESET_WATCHDOG`. native_sim only answers POR/SOFTWARE.
- **stack_min_free** — `k_thread_stack_space_get()` on the watched thread
  (`CONFIG_THREAD_STACK_INFO` + `CONFIG_INIT_STACKS`). Clamped to `u16`.
- **pools[]** — per-pool resource headroom from `remappr_budget_from_keymap()`
  (`CONFIG_REMAPPR_RESOURCE_BUDGET`); `BUDGET_VALID` set only when a keymap +
  pools are supplied.

## Notes / follow-ups

- `GET_DIAGNOSTICS` is read-only and **stays open** under the §19 control auth
  (Phase I); only mutating verbs are gated by a session.
- `keyboard_node` reports the dispatch thread's stack (the handler runs there)
  and does not yet supply a keymap/pools, so `BUDGET_VALID` is clear on it until
  the active pools are threaded through — a later, additive step.
- The mouse and the dongle (device-config service) have no boot state: role and
  personality come from the image's identity, `config_present` from the store
  and `config_valid` from whether the active config applied. The mouse reports
  its radio link; the dongle has no link of its own and leaves it invalid.
- New fields grow the frame behind `REMAPPR_DIAG_FRAME_VERSION`; a host that
  knows only an older version rejects a newer frame (`ERR_VERSION`) rather than
  misreading it.
