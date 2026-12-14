/*
 * Remappr role manager — Zephyr glue (§5/§29, Phase D).
 *
 * The Zephyr-aware companion to the pure <remappr/role_mgr.h>: it resolves a
 * declared personality against the board's capabilities and then drives the
 * link-time module registry (remappr_module_mgr_run) with the resulting request
 * mask. The decision logic itself stays in the pure lib; this layer only wires
 * the resolution to the module manager so the boot path can call one function.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_ROLE_MGR_SVC_H_
#define REMAPPR_ROLE_MGR_SVC_H_

#include <remappr/role_mgr.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Resolve @p declared against @p board, then init/start the enabled modules and
 * stop the disabled ones via the module manager.
 *
 * @p requested_modules is the optional-module request mask from the active
 * config (0 = use the personality's defaults). @p out is ALWAYS written with the
 * resolution (role, personality, enabled-module mask, fallback flag); inspect
 * @c out->fallback to detect a degraded (safe-default) resolution.
 *
 * @return 0, or the first negative result from a module init/start. A resolution
 *         fallback is NOT itself an error here (modules still run for whatever
 *         the board provides); it is surfaced via @c out->fallback.
 */
int remappr_role_mgr_apply(const struct remappr_capabilities *board,
			   enum remappr_personality declared,
			   uint32_t requested_modules,
			   struct remappr_role_output *out);

/**
 * Start the runtime modules @p personality asks for on this image: resolve it
 * against remappr_caps_runtime() (devicetree + build + registered parts) and run
 * the module manager. Apps call this once, instead of starting UI services by
 * hand; a module whose hardware or service is absent simply stays off.
 *
 * @return 0, or the first negative result from a module init/start.
 */
int remappr_modules_start(enum remappr_personality personality);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_ROLE_MGR_SVC_H_ */
