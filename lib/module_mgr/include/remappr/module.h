/*
 * Remappr runtime module contract (§5/§7).
 *
 * One uniform lifecycle for config-gated, lifecycle-managed services so the
 * firmware can "compile many modules, run only what the active config needs".
 * This header is the PURE part: the struct + the manager's selection/drive
 * logic, operating on a plain array of modules. It has no Zephyr dependency and
 * is unit-tested on native_sim with a synthetic array.
 *
 * Modules register themselves at link time and the running image walks them via
 * the glue header <remappr/module_mgr.h> (REMAPPR_MODULE_DEFINE +
 * remappr_module_mgr_run); that is the only Zephyr-aware part.
 *
 * Unconditional, ordered HAL bring-up keeps using SYS_INIT; this contract is for
 * services the role/personality selects at runtime.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_MODULE_H_
#define REMAPPR_MODULE_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/capabilities.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start classes (@ref remappr_module.priority_class): lower classes start
 * first; modules of one class start in link order. Parts are P0 (the hardware
 * the others read); the UI services (RGB, haptic, OLED) are P4.
 */
#define REMAPPR_MODULE_P0 0U
#define REMAPPR_MODULE_P1 1U
#define REMAPPR_MODULE_P2 2U
#define REMAPPR_MODULE_P3 3U
#define REMAPPR_MODULE_P4 4U
#define REMAPPR_MODULE_P5 5U
#define REMAPPR_MODULE_P6 6U
#define REMAPPR_MODULE_CLASSES 7U

/**
 * A runtime module. All callbacks are optional (NULL = nothing to do) and return
 * the standard 0 / negative result (see docs/standards/error-handling.md).
 *
 * Enablement: a module runs iff the board provides every bit in @ref
 * required_caps AND it is requested. @ref request_bits are the capability bits a
 * personality must ask for to activate this module; 0 means "always on once its
 * hardware is present" (core services like control/config). The request mask
 * reuses the enum remappr_capability bit-space.
 */
struct remappr_module {
	const char *name;
	uint32_t    required_caps; /* board must provide these (enum remappr_capability) */
	uint32_t    request_bits;  /* personality must request these; 0 = always on */
	uint8_t     priority_class; /* REMAPPR_MODULE_P0..P6: start order, low first */

	int  (*init)(void);                                       /* acquire resources */
	int  (*start)(void);                                      /* go live           */
	int  (*stop)(void);                                       /* quiesce           */
	int  (*apply_config)(const uint8_t *blob, size_t len);    /* re-apply config   */
	int  (*get_capabilities)(struct remappr_capabilities *out);
	void (*process)(void);                                    /* optional tick     */
};

/** True iff @p m should run given the board's caps and the requested mask. */
bool remappr_module_enabled(const struct remappr_module *m,
			    const struct remappr_capabilities *board, uint32_t requested);

/**
 * Drive an array of @p count modules: init+start each enabled module, stop each
 * disabled one, class by class (P0 first, @ref remappr_module.priority_class),
 * in array order within a class. A class above P6 runs last, as P6. One
 * module's failure does not block the others.
 *
 * @return 0, or the first negative result returned by an init/start callback.
 */
int remappr_module_apply_array(const struct remappr_module *mods, size_t count,
			       const struct remappr_capabilities *board, uint32_t requested);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_MODULE_H_ */
