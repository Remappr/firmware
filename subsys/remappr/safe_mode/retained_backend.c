/*
 * Retained-RAM backend for the safe-mode boot counter (§G, Phase G).
 *
 * Backs the pure FSM's persisted-state seam with a small `__noinit` RAM region:
 * the C runtime does NOT clear it, so it survives a soft / watchdog / pin reset
 * (the resets a crash-loop produces) yet a true power cycle starts it as garbage
 * — the FSM treats a bad magic as a clean start, so the counter clears on a real
 * power-off. This is the §14 "main-retained-SRAM" substrate, chosen over a
 * VBAT-backed backup-SRAM region precisely so a user power-cycle reliably clears
 * a stuck recovery state (see docs/standards). The record carries a CRC so
 * leftover bytes can't pass for a valid state. A future upgrade can back this
 * with the Zephyr retention subsystem (an explicit DT region the bootloader
 * keeps out of); `__noinit` is the minimal backing that links on every board.
 *
 * Mirrors remappr_config_store_flash_backend(): a static backend handed to the
 * pure logic, which owns all the policy.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/safe_mode.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/crc.h>
#include <string.h>

/* The state plus a CRC-32 over it. The region is not cleared at reset and may
 * have been used by the bootloader in between, so a magic value alone could be
 * matched by leftover bytes, giving a random boot count or a FORCED flag. A
 * CRC mismatch reads as "no history", the same as a power cycle. */
struct retained_rec {
	uint8_t  state[sizeof(struct remappr_safe_mode_state)];
	uint32_t crc;
};

static __noinit struct retained_rec retained;

static int sm_load(void *ctx, void *dst, size_t len)
{
	ARG_UNUSED(ctx);
	if (len > sizeof(retained.state)) {
		return -1;
	}
	if (crc32_ieee(retained.state, sizeof(retained.state)) != retained.crc) {
		return -1;
	}
	memcpy(dst, retained.state, len);
	return 0;
}

static int sm_store(void *ctx, const void *src, size_t len)
{
	ARG_UNUSED(ctx);
	if (len > sizeof(retained.state)) {
		return -1;
	}
	memset(retained.state, 0, sizeof(retained.state));
	memcpy(retained.state, src, len);
	retained.crc = crc32_ieee(retained.state, sizeof(retained.state));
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
