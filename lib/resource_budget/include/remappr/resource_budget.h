/*
 * Remappr resource budget — the static/memory slice of resource validation
 * (§15). A decoded config must fit the device's fixed, compile-time pools
 * (caller-owned, no heap). The behavior decoder already rejects an oversized
 * config with ERR_BOUNDS; this module makes that budget explicit and, crucially,
 * REPORTS headroom (used vs capacity per pool) so the host app and diagnostics
 * can show "37/64 combos used" instead of a bare pass/fail.
 *
 * Pure C over the decoded keymap + the caller's pools, so it is native_sim
 * unit-tested. The dynamic dims (CPU, DMA, RF airtime, USB bandwidth, power,
 * audio buffers) are reserved below but not computed — they need audio + an
 * active radio + a running scheduler to be meaningful.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RESOURCE_BUDGET_H_
#define REMAPPR_RESOURCE_BUDGET_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/config_blob.h>   /* struct remappr_config_pools, result enum */
#include <remappr/behavior_table.h> /* struct remappr_keymap */

#ifdef __cplusplus
extern "C" {
#endif

/** One budgeted resource: how much a config uses vs how much the device has. */
struct remappr_resource_item {
	uint32_t used;
	uint32_t capacity;
};

/**
 * Static resource budget for a decoded config. Each item compares the decoded
 * keymap's counts against the caller's pool capacities. Items whose used count
 * is not exposed by the keymap (raw backing pools: behavior records, combo
 * position lists, macro steps, …) are omitted; these are still enforced by the
 * decoder's bounds checks.
 *
 * Dynamic-dimension fields (CPU/DMA/RF/USB/power/audio) are intentionally NOT
 * present yet — see the file header.
 */
struct remappr_resource_budget {
	struct remappr_resource_item cells;         /* num_layers * num_positions */
	struct remappr_resource_item combos;
	struct remappr_resource_item subs;
	struct remappr_resource_item macros;
	struct remappr_resource_item conditionals;
	struct remappr_resource_item key_overrides;
	struct remappr_resource_item leaders;
	// pattern-check: skip one budget item appended to an existing POD struct
	struct remappr_resource_item encoders;      /* §4a encoder bindings */
	struct remappr_resource_item sliders;       /* TBL_SLIDER bindings */
};

/**
 * Fill @p out with the used/capacity figures for @p km against @p pools. Pure;
 * does not validate — use remappr_budget_ok() / remappr_budget_check() for that.
 */
void remappr_budget_from_keymap(const struct remappr_keymap *km,
				const struct remappr_config_pools *pools,
				struct remappr_resource_budget *out);

/** True iff every item is within budget (used <= capacity). */
bool remappr_budget_ok(const struct remappr_resource_budget *b);

/**
 * Name of the first over-budget item (stable string for logs/diagnostics), or
 * NULL when everything fits.
 */
const char *remappr_budget_overflow(const struct remappr_resource_budget *b);

/**
 * Compute the budget for @p km against @p pools into @p out and return whether
 * it fits.
 *
 * @return REMAPPR_CONFIG_OK, or REMAPPR_CONFIG_ERR_BUDGET if any pool overflows.
 */
int remappr_budget_check(const struct remappr_keymap *km,
			 const struct remappr_config_pools *pools,
			 struct remappr_resource_budget *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RESOURCE_BUDGET_H_ */
