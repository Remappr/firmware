/*
 * Remappr diagnostics — Zephyr glue (§20, Phase H).
 *
 * The Zephyr-aware companion to the pure <remappr/diagnostics.h>: it READS the
 * live diagnostic values an app holds or the kernel exposes — the resolved role
 * + personality and config flags (from the boot state), the safe-mode boot
 * counter, the active config version (config store), the registered module count
 * (the link-time module registry), per-pool resource headroom (a decoded keymap
 * + pools), the hardware reset cause (hwinfo), and a watched thread's stack
 * high-water — and fills a struct remappr_diagnostics. The codec itself stays in
 * the pure lib; this layer only gathers the inputs so a control diag source can
 * call one function.
 *
 * Every source is optional: pass NULL for any you do not have, and the matching
 * field is left zero with its *_valid flag clear. Fields whose backing kernel
 * feature is not built (CONFIG_HWINFO, CONFIG_THREAD_STACK_INFO, the relevant
 * REMAPPR_* libs) are likewise reported invalid rather than failing the call.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DIAGNOSTICS_SVC_H_
#define REMAPPR_DIAGNOSTICS_SVC_H_

#include <remappr/diagnostics.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_boot_state;
struct remappr_safe_persist_backend;
struct remappr_config_store;
struct remappr_keymap;
struct remappr_config_pools;
struct k_thread;

/**
 * The live sources remappr_diagnostics_collect() reads from. All optional —
 * a NULL member leaves the corresponding field zero / invalid.
 */
struct remappr_diag_sources {
	/** Resolved role/personality + config flags captured by remappr_boot_run. */
	const struct remappr_boot_state *boot;
	/** Safe-mode persisted backend, for the boot-attempt counter. */
	const struct remappr_safe_persist_backend *safe;
	/** Config store, for the active config_version. */
	struct remappr_config_store *store;
	/** Decoded keymap + pools, for per-pool resource headroom. */
	const struct remappr_keymap *keymap;
	const struct remappr_config_pools *pools;
	/** Thread whose stack high-water is reported. */
	struct k_thread *watch_thread;
	/** Battery state-of-charge 0..100 (§20 v2); NULL if the node has no
	 *  battery / no current reading. */
	const uint8_t *battery_soc;
	/** Radio link state (enum remappr_diag_link, §20 v2); NULL if the node has
	 *  no radio link. uptime is read from the kernel and needs no source. */
	const uint8_t *link_state;
};

/**
 * Fill @p out from @p src, reading whatever live values are available.
 *
 * @p out is always fully written (zeroed first), so it is safe to encode even
 * if @p src is NULL (an all-zero snapshot).
 */
void remappr_diagnostics_collect(const struct remappr_diag_sources *src,
				 struct remappr_diagnostics *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DIAGNOSTICS_SVC_H_ */
