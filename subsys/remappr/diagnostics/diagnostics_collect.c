/*
 * Remappr diagnostics — Zephyr glue (see subsys/remappr/diagnostics/include/remappr/diagnostics_svc.h).
 * Reads the live values the spine resolved and fills the pure snapshot the
 * GET_DIAGNOSTICS control verb serializes. Every source is optional and every
 * kernel-feature read degrades to "invalid" rather than failing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/diagnostics_svc.h>
#include <remappr/boot.h>

#include <string.h>

#include <zephyr/kernel.h>

#ifdef CONFIG_HWINFO
#include <zephyr/drivers/hwinfo.h>
#endif
#ifdef CONFIG_REMAPPR_SAFE_MODE
#include <remappr/safe_mode.h>
#endif
#ifdef CONFIG_REMAPPR_CONFIG_STORE
#include <remappr/config_store.h>
#include <zephyr/sys/byteorder.h>
#endif
#ifdef CONFIG_REMAPPR_MODULE_MGR
#include <remappr/module_mgr.h>
#endif
#ifdef CONFIG_REMAPPR_RESOURCE_BUDGET
#include <remappr/resource_budget.h>
#endif

/* static inline so it never warns when neither the stack nor budget block (its
 * only callers, each behind its own CONFIG) compiles. */
static inline uint16_t clamp16(uint32_t v)
{
	return v > 0xFFFFU ? (uint16_t)0xFFFFU : (uint16_t)v;
}

void remappr_diagnostics_collect(const struct remappr_diag_sources *src,
				 struct remappr_diagnostics *out)
{
	if (out == NULL) {
		return;
	}
	memset(out, 0, sizeof(*out));
	if (src == NULL) {
		return;
	}

	if (src->boot != NULL) {
		const struct remappr_boot_state *bs = src->boot;

		out->role            = (uint8_t)bs->role.role;
		out->personality     = (uint8_t)bs->role.personality;
		out->role_fallback   = bs->role.fallback;
		out->enabled_modules = bs->role.enabled_modules;
		out->config_present  = bs->config_present;
		out->config_valid    = bs->config_valid;
#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
		out->safe_mode       = bs->safe_mode;
#endif
	}

#ifdef CONFIG_REMAPPR_MODULE_MGR
	out->module_count = (uint8_t)remappr_module_mgr_count();
#endif

#ifdef CONFIG_REMAPPR_SAFE_MODE
	if (src->safe != NULL) {
		struct remappr_safe_mode_state st;

		if (remappr_safe_mode_load(src->safe, &st) == 0) {
			out->boot_attempts = st.boot_attempts;
		}
	}
#endif

#ifdef CONFIG_REMAPPR_CONFIG_STORE
	if (src->store != NULL) {
		const uint8_t *buf;
		size_t len;

		if (remappr_config_store_active(src->store, &buf, &len) ==
			    REMAPPR_STORE_OK &&
		    len >= 12) {
			out->config_version = sys_get_le32(&buf[8]);
		}
	}
#endif

#ifdef CONFIG_HWINFO
	{
		uint32_t cause = 0;

		if (hwinfo_get_reset_cause(&cause) == 0) {
			out->reset_cause = cause;
			out->reset_cause_valid = true;
		}
	}
#endif

	/* k_thread_stack_space_get()'s impl exists only with BOTH symbols (kernel
	 * guards it on INIT_STACKS && THREAD_STACK_INFO), so require both here. */
#if defined(CONFIG_THREAD_STACK_INFO) && defined(CONFIG_INIT_STACKS)
	if (src->watch_thread != NULL) {
		size_t unused = 0;

		if (k_thread_stack_space_get(src->watch_thread, &unused) == 0) {
			out->stack_min_free = clamp16((uint32_t)unused);
			out->stack_valid = true;
		}
	}
#endif

#ifdef CONFIG_REMAPPR_RESOURCE_BUDGET
	if (src->keymap != NULL && src->pools != NULL) {
		struct remappr_resource_budget b;

		remappr_budget_from_keymap(src->keymap, src->pools, &b);

		/* Map field-by-field in the wire pool order (enum remappr_diag_pool). */
		out->pools[REMAPPR_DIAG_POOL_CELLS].used         = clamp16(b.cells.used);
		out->pools[REMAPPR_DIAG_POOL_CELLS].capacity     = clamp16(b.cells.capacity);
		out->pools[REMAPPR_DIAG_POOL_COMBOS].used        = clamp16(b.combos.used);
		out->pools[REMAPPR_DIAG_POOL_COMBOS].capacity    = clamp16(b.combos.capacity);
		out->pools[REMAPPR_DIAG_POOL_SUBS].used          = clamp16(b.subs.used);
		out->pools[REMAPPR_DIAG_POOL_SUBS].capacity      = clamp16(b.subs.capacity);
		out->pools[REMAPPR_DIAG_POOL_MACROS].used        = clamp16(b.macros.used);
		out->pools[REMAPPR_DIAG_POOL_MACROS].capacity    = clamp16(b.macros.capacity);
		out->pools[REMAPPR_DIAG_POOL_CONDITIONALS].used     = clamp16(b.conditionals.used);
		out->pools[REMAPPR_DIAG_POOL_CONDITIONALS].capacity = clamp16(b.conditionals.capacity);
		out->pools[REMAPPR_DIAG_POOL_KEY_OVERRIDES].used     = clamp16(b.key_overrides.used);
		out->pools[REMAPPR_DIAG_POOL_KEY_OVERRIDES].capacity = clamp16(b.key_overrides.capacity);
		out->pools[REMAPPR_DIAG_POOL_LEADERS].used       = clamp16(b.leaders.used);
		out->pools[REMAPPR_DIAG_POOL_LEADERS].capacity   = clamp16(b.leaders.capacity);

		out->budget_ok = remappr_budget_ok(&b);
		out->budget_valid = true;
	}
#endif

	/* v2 (§20): uptime is always available under the kernel; battery + link
	 * state ride optional sources (NULL → left unknown, like every other). */
	out->uptime_s = (uint32_t)(k_uptime_get() / 1000);
	out->uptime_valid = true;

	if (src->battery_soc != NULL) {
		out->battery_soc = *src->battery_soc;
		out->battery_valid = true;
	}
	if (src->link_state != NULL) {
		out->link_state = *src->link_state;
		out->link_valid = true;
	}
}
