<!-- SPDX-License-Identifier: Apache-2.0 -->
# Remappr runtime module contract

> **Status: placeholder (Phase A).** The contract is *defined and implemented in Phase C*
> (`include/remappr/module.h` + `lib/module_mgr/` + `subsys/remappr/module_mgr/`). This
> file is filled in then. The shape below is the agreed target so reviewers know what is
> coming.

## Intent

Today every `subsys/remappr/` service has its own ad-hoc init shape, so "compile many
modules, run only the ones the active config needs" is impossible. The module contract
gives every config-gated, lifecycle-managed service one uniform interface, registered at
link time (Zephyr iterable sections — no RAM cost, no central edited list).

Unconditional ordered HAL bring-up keeps using `SYS_INIT`; the module contract is for
services the role/personality selects at runtime.

## Target shape (finalised in Phase C)

```c
struct remappr_module {
        const char *name;
        uint32_t    required_caps;   /* bitmask vs struct remappr_capabilities */
        uint8_t     priority_class;  /* reserved (P0..P6); scheduler deferred   */

        int  (*init)(void);
        int  (*start)(void);
        int  (*stop)(void);
        int  (*apply_config)(const uint8_t *blob, size_t len);
        int  (*get_capabilities)(struct remappr_capabilities *out);
        void (*process)(void);       /* optional cooperative tick; NULL ok      */
};

#define REMAPPR_MODULE_DEFINE(_name, ...) /* STRUCT_SECTION_ITERABLE(...) */
```

Lifecycle: `init` (acquire resources, no side effects) → `start` (go live) → `stop`
(quiesce). `apply_config` re-applies a new blob without a full restart where possible.
All return the standard `0`/negative result (see [error-handling.md](error-handling.md)).

A module is **enabled** only when `required_caps ⊆ board capabilities` *and* the active
config demands it; the module manager drives `init`/`start` on enabled modules and `stop`
on the rest.
