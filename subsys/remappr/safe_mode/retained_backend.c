/*
 * Retained-RAM backend for the safe-mode boot counter (§G, Phase G).
 *
 * Backs the pure FSM's persisted-state seam with a small `__noinit` RAM region:
 * the C runtime does NOT clear it, so it survives a soft / watchdog / pin reset
 * (the resets a crash-loop produces) yet a true power cycle starts it as garbage
 * — the FSM treats a bad magic as a clean start, so the counter clears on a real
 * power-off. This is the §14 "main-retained-SRAM" substrate, chosen over a
 * VBAT-backed backup-SRAM region precisely so a user power-cycle reliably clears
 * a stuck recovery state (see docs/standards). A future upgrade can back this
 * with the Zephyr retention subsystem (CRC + an explicit DT region); `__noinit`
 * is the minimal viable backing that links on every board.
 *
 * Mirrors remappr_config_store_flash_backend(): a static backend handed to the
 * pure logic, which owns all the policy.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/safe_mode.h>

#include <zephyr/kernel.h>
#include <string.h>

static __noinit uint8_t retained[sizeof(struct remappr_safe_mode_state)];

static int sm_load(void *ctx, void *dst, size_t len)
{
	ARG_UNUSED(ctx);
	if (len > sizeof(retained)) {
		return -1;
	}
	memcpy(dst, retained, len);
	return 0;
}

static int sm_store(void *ctx, const void *src, size_t len)
{
	ARG_UNUSED(ctx);
	if (len > sizeof(retained)) {
		return -1;
	}
	memcpy(retained, src, len);
	return 0;
}

static const struct remappr_safe_persist_backend backend = {
	.ctx   = NULL,
	.load  = sm_load,
	.store = sm_store,
};

const struct remappr_safe_persist_backend *remappr_safe_mode_retained_backend(void)
{
	return &backend;
}
