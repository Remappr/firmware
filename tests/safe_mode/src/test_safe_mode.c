/*
 * Safe-mode FSM unit tests (§G, Phase G): the pure boot-attempt counter trips
 * into recovery after N un-confirmed boots or on an explicit forced request,
 * and mark_good() resets it. Exercised over an in-RAM persisted-state backend
 * that can simulate a cold/garbage region and a failing store, mirroring the
 * config_store tests' RAM-backend idiom.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/safe_mode.h>
#include <zephyr/ztest.h>
#include <string.h>

/* ---- in-RAM persisted-state backend ------------------------------------- */

struct ram_persist {
	uint8_t buf[sizeof(struct remappr_safe_mode_state)];
	bool    present;     /* false = uninitialized region (load fails)    */
	bool    store_fails; /* simulate a backend that cannot persist       */
	int     load_calls;
	int     store_calls;
};

static int ram_load(void *ctx, void *dst, size_t len)
{
	struct ram_persist *r = ctx;

	r->load_calls++;
	if (!r->present || len > sizeof(r->buf)) {
		return -1;
	}
	memcpy(dst, r->buf, len);
	return 0;
}

static int ram_store(void *ctx, const void *src, size_t len)
{
	struct ram_persist *r = ctx;

	r->store_calls++;
	if (r->store_fails || len > sizeof(r->buf)) {
		return -1;
	}
	memcpy(r->buf, src, len);
	r->present = true;
	return 0;
}

static struct ram_persist g_ram;
static const struct remappr_safe_persist_backend g_be = {
	.ctx   = &g_ram,
	.load  = ram_load,
	.store = ram_store,
};

/* Force a specific persisted state into the backed region (for cold/garbage/
 * saturation setups that boot_begin() would otherwise take many calls to reach). */
static void seed(const struct remappr_safe_mode_state *st)
{
	memcpy(g_ram.buf, st, sizeof(*st));
	g_ram.present = true;
}

static void reset_backend(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&g_ram, 0, sizeof(g_ram)); /* present=false => clean start */
}

/* ---- boot counter ------------------------------------------------------- */

ZTEST(safe_mode, test_cold_start_counts_first_boot)
{
	/* A virgin region: first boot is attempt 1, well under the threshold. */
	enum remappr_safe_boot_decision d =
		remappr_safe_mode_boot_begin(&g_be, 3);

	zassert_equal(d, REMAPPR_SAFE_BOOT_NORMAL);

	struct remappr_safe_mode_state st;
	remappr_safe_mode_load(&g_be, &st);
	zassert_equal(st.magic, REMAPPR_SAFE_MODE_MAGIC);
	zassert_equal(st.boot_attempts, 1);
	zassert_equal(st.flags, 0);
	zassert_true(g_ram.present); /* boot_begin persisted the increment */
}

ZTEST(safe_mode, test_counter_trips_at_threshold)
{
	/* Three boots that never confirm good: the third hits the threshold. */
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_NORMAL);
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_NORMAL);
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_RECOVERY);

	/* And it stays in recovery for every subsequent boot until mark_good. */
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_RECOVERY);
}

ZTEST(safe_mode, test_mark_good_resets_counter_and_records_version)
{
	remappr_safe_mode_boot_begin(&g_be, 3);
	remappr_safe_mode_boot_begin(&g_be, 3); /* attempts == 2 */

	zassert_equal(remappr_safe_mode_mark_good(&g_be, 0xABCDu), 0);

	struct remappr_safe_mode_state st;
	remappr_safe_mode_load(&g_be, &st);
	zassert_equal(st.boot_attempts, 0);
	zassert_equal(st.last_good_version, 0xABCDu);

	/* Next boot starts a fresh count. */
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_NORMAL);
	remappr_safe_mode_load(&g_be, &st);
	zassert_equal(st.boot_attempts, 1);
}

ZTEST(safe_mode, test_threshold_zero_disables_count)
{
	/* threshold 0 => count-based tripping is off; only FORCED can trip. */
	for (int i = 0; i < 10; i++) {
		zassert_equal(remappr_safe_mode_boot_begin(&g_be, 0),
			      REMAPPR_SAFE_BOOT_NORMAL);
	}
}

ZTEST(safe_mode, test_double_call_counts_twice)
{
	/* Documents the once-per-boot contract: two begins in one "boot" count
	 * two attempts, so threshold 2 trips on the second call. */
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 2), REMAPPR_SAFE_BOOT_NORMAL);
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 2), REMAPPR_SAFE_BOOT_RECOVERY);
}

ZTEST(safe_mode, test_saturates_without_wrapping)
{
	/* A counter pinned at UINT16_MAX must not wrap back under the threshold
	 * and silently escape recovery. */
	struct remappr_safe_mode_state st = {
		.magic         = REMAPPR_SAFE_MODE_MAGIC,
		.boot_attempts = UINT16_MAX,
	};
	seed(&st);

	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_RECOVERY);
	remappr_safe_mode_load(&g_be, &st);
	zassert_equal(st.boot_attempts, UINT16_MAX);
}

/* ---- forced recovery ---------------------------------------------------- */

ZTEST(safe_mode, test_force_recovery_latches_and_overrides_count)
{
	zassert_equal(remappr_safe_mode_force_recovery(&g_be), 0);

	/* Forced wins even with threshold 0 and the count below any threshold. */
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 0), REMAPPR_SAFE_BOOT_RECOVERY);
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 100), REMAPPR_SAFE_BOOT_RECOVERY);

	struct remappr_safe_mode_state st;
	remappr_safe_mode_load(&g_be, &st);
	zassert_true((st.flags & REMAPPR_SAFE_FLAG_FORCED) != 0);
}

ZTEST(safe_mode, test_mark_good_clears_forced)
{
	remappr_safe_mode_force_recovery(&g_be);
	zassert_equal(remappr_safe_mode_mark_good(&g_be, 1), 0);

	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 0), REMAPPR_SAFE_BOOT_NORMAL);

	struct remappr_safe_mode_state st;
	remappr_safe_mode_load(&g_be, &st);
	zassert_equal(st.flags & REMAPPR_SAFE_FLAG_FORCED, 0);
}

/* ---- robustness: garbage region, NULL backend, store failure ------------ */

ZTEST(safe_mode, test_garbage_magic_is_clean_start)
{
	/* A region with the wrong magic (uninitialized retention) must not be
	 * trusted: its bogus high attempt count is discarded. */
	struct remappr_safe_mode_state st = {
		.magic         = 0xDEADBEEFu,
		.boot_attempts = 9999u,
		.flags         = REMAPPR_SAFE_FLAG_FORCED,
	};
	seed(&st);

	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 3), REMAPPR_SAFE_BOOT_NORMAL);
	remappr_safe_mode_load(&g_be, &st);
	zassert_equal(st.boot_attempts, 1);
	zassert_equal(st.flags, 0);
}

ZTEST(safe_mode, test_null_backend_is_clean_start)
{
	/* No backend at all: every boot looks like a fresh first boot (the count
	 * cannot persist), so a low threshold still trips on this boot. */
	zassert_equal(remappr_safe_mode_boot_begin(NULL, 3), REMAPPR_SAFE_BOOT_NORMAL);
	zassert_equal(remappr_safe_mode_boot_begin(NULL, 1), REMAPPR_SAFE_BOOT_RECOVERY);

	struct remappr_safe_mode_state st;
	zassert_equal(remappr_safe_mode_load(NULL, &st), 0);
	zassert_equal(st.magic, REMAPPR_SAFE_MODE_MAGIC);
	zassert_equal(st.boot_attempts, 0);
}

ZTEST(safe_mode, test_store_failure_still_returns_verdict)
{
	g_ram.store_fails = true;

	/* boot_begin's verdict stands even when it cannot persist the increment. */
	zassert_equal(remappr_safe_mode_boot_begin(&g_be, 1), REMAPPR_SAFE_BOOT_RECOVERY);

	/* The mutating calls report the store failure. */
	zassert_true(remappr_safe_mode_mark_good(&g_be, 1) < 0);
	zassert_true(remappr_safe_mode_force_recovery(&g_be) < 0);
}

ZTEST(safe_mode, test_load_rejects_null_out)
{
	zassert_equal(remappr_safe_mode_load(&g_be, NULL), -1);
}

/* ---- 5->2 slot-role mapping --------------------------------------------- */

ZTEST(safe_mode, test_slot_role_source_mapping)
{
	zassert_equal(remappr_safe_mode_slot_source(REMAPPR_SLOT_FACTORY),
		      REMAPPR_SLOT_SRC_BUILTIN);
	zassert_equal(remappr_safe_mode_slot_source(REMAPPR_SLOT_SAFE),
		      REMAPPR_SLOT_SRC_BUILTIN);
	zassert_equal(remappr_safe_mode_slot_source(REMAPPR_SLOT_ACTIVE),
		      REMAPPR_SLOT_SRC_STORE);
	/* Reserved vocabulary has no physical backing yet. */
	zassert_equal(remappr_safe_mode_slot_source(REMAPPR_SLOT_STAGED),
		      REMAPPR_SLOT_SRC_NONE);
	zassert_equal(remappr_safe_mode_slot_source(REMAPPR_SLOT_BACKUP),
		      REMAPPR_SLOT_SRC_NONE);
}

ZTEST_SUITE(safe_mode, NULL, NULL, reset_backend, NULL, NULL);
