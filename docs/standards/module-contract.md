<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Remappr runtime module contract

Implemented in Phase C: `lib/module_mgr/include/remappr/module.h` (pure contract + manager
logic), `subsys/remappr/module_mgr/include/remappr/module_mgr.h` (link-time registration + walker),
`lib/module_mgr/` (pure), `subsys/remappr/module_mgr/` (glue + linker registry).

## Intent

Give every config-gated, lifecycle-managed service one uniform interface so the
firmware can "compile many modules, run only the ones the active config +
board capabilities allow." Modules self-register at link time into a const
(ROM) iterable section — zero RAM for the registry, no central edited list.

Unconditional, ordered HAL bring-up keeps using `SYS_INIT`. The module contract
is for services the role/personality selects at runtime.

## The contract

```c
struct remappr_module {
        const char *name;
        uint32_t    required_caps;  /* board must provide these (enum remappr_capability) */
        uint32_t    request_bits;   /* personality must request these; 0 = always on */
        uint8_t     priority_class; /* reserved (P0..P6); scheduler deferred */

        int  (*init)(void);                                    /* acquire resources */
        int  (*start)(void);                                   /* go live           */
        int  (*stop)(void);                                    /* quiesce           */
        int  (*apply_config)(const uint8_t *blob, size_t len); /* re-apply config   */
        int  (*get_capabilities)(struct remappr_capabilities *out);
        void (*process)(void);                                 /* optional tick; NULL ok */
};
```

All callbacks are optional (NULL = nothing to do) and return the standard
`0`/negative result (see [error-handling.md](error-handling.md)).

## Enablement rule

A module runs iff:

1. the board provides **every** bit in `required_caps`, **and**
2. it is requested: `request_bits == 0` (core/always-on once its hardware is
   present) **or** all `request_bits` are present in the requested mask.

`remappr_module_apply_array()` (pure) init+starts each enabled module and stops
each disabled one; one module's failure does not block the others, and the first
negative result is surfaced.

## Registering a module

In a glue source file (`subsys/remappr/...`):

```c
#include <remappr/module_mgr.h>

REMAPPR_MODULE_DEFINE(rgb_led_module,
        .name = "rgb_led",
        .required_caps = REMAPPR_CAP_RGB,
        .request_bits = REMAPPR_CAP_RGB,
        .init = rgb_led_module_init,
        .start = rgb_led_module_start,
        .stop = rgb_led_module_stop);
```

The running image drives them all with
`remappr_module_mgr_run(remappr_board_caps(), requested_mask)` — wired into the
unified boot path in Phase D.

## Adoption

Wrap existing services as modules **one at a time**, behind their existing
Kconfig gates; the legacy direct-init path stays until an app opts into the
unified boot path (Phase D). Do not convert everything in one pass.
