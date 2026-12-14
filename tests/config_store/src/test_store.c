/*
 * Dual-slot config store suite (§19): boot selection (highest valid
 * config_version), staged write + commit (atomic flip), monotonic-version
 * guard, rollback, and corrupt-slot fallback. Runs on native_sim with a RAM
 * backend — no real flash.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_store.h>
#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */
#include <zephyr/ztest.h>

#define U_A 0x04
#define SLOT_SZ 4096

static uint8_t ram[REMAPPR_CONFIG_SLOTS][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct remappr_config_store store;

static int r_read(void *ctx, uint8_t slot, uint32_t off, void *dst, size_t len)
{
	ARG_UNUSED(ctx);
	memcpy(dst, &ram[slot][off], len);
	return 0;
}

static int r_erase(void *ctx, uint8_t slot)
{
	ARG_UNUSED(ctx);
	memset(ram[slot], 0xFF, SLOT_SZ);
	return 0;
}

static int r_write(void *ctx, uint8_t slot, uint32_t off, const void *src,
		   size_t len)
{
	ARG_UNUSED(ctx);
	memcpy(&ram[slot][off], src, len);
	return 0;
}

static const struct remappr_flash_backend be = {
	.ctx = NULL,
	.slot_size = SLOT_SZ,
	.read = r_read,
	.erase = r_erase,
	.write = r_write,
};

/* A minimal valid blob carrying config_version = ver. */
static void build_blob(struct bb *b, uint32_t ver)
{
	static const uint16_t binds[2] = {0, 0};

	bb_init(b);
	bb_layer(b, 1, 2, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 2);
	bb_finalize(b, 2, 1, ver);
}

static int push(uint32_t ver)
{
	struct bb b;
	int rc;

	build_blob(&b, ver);
	rc = remappr_config_store_stage_begin(&store);
	if (rc != REMAPPR_STORE_OK) {
		return rc;
	}
	rc = remappr_config_store_stage_write(&store, b.buf, b.len);
	if (rc != REMAPPR_STORE_OK) {
		return rc;
	}
	return remappr_config_store_commit(&store);
}

static void wipe(void)
{
	memset(ram[0], 0xFF, SLOT_SZ);
	memset(ram[1], 0xFF, SLOT_SZ);
}

ZTEST(config_store, test_empty_no_active)
{
	wipe();
	zassert_equal(remappr_config_store_init(&store, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_ERR_NO_ACTIVE);
	zassert_false(remappr_config_store_has_active(&store));
}

ZTEST(config_store, test_first_commit_activates)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	zassert_true(remappr_config_store_has_active(&store));
	zassert_equal(store.active_version, 5);

	const uint8_t *buf;
	size_t len;

	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_OK);
	zassert_true(len > REMAPPR_BLOB_HEADER_LEN);
}

ZTEST(config_store, test_newer_version_flips_slot)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	int first = remappr_config_store_active_index(&store);

	zassert_equal(push(6), REMAPPR_STORE_OK);
	int second = remappr_config_store_active_index(&store);

	zassert_not_equal(first, second, "commit flips to the other slot");
	zassert_equal(store.active_version, 6);
}

ZTEST(config_store, test_older_version_rejected)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	zassert_equal(push(6), REMAPPR_STORE_OK);
	int active = remappr_config_store_active_index(&store);

	zassert_equal(push(3), REMAPPR_STORE_ERR_VERSION, "stale config refused");
	zassert_equal(store.active_version, 6, "active unchanged");
	zassert_equal(remappr_config_store_active_index(&store), active);
}

ZTEST(config_store, test_rollback_keeps_active)
{
	struct bb b;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);

	build_blob(&b, 9);
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_stage_write(&store, b.buf, b.len),
		      REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_rollback(&store), REMAPPR_STORE_OK);
	zassert_equal(store.active_version, 5, "rollback discards staged config");
}

ZTEST(config_store, test_reinit_selects_highest)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	(void)push(5);
	(void)push(6);

	/* Fresh store over the same RAM: must pick the highest valid version. */
	struct remappr_config_store s2;

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 6);
}

ZTEST(config_store, test_corrupt_active_falls_back)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	(void)push(5); /* slot 1 */
	(void)push(6); /* slot 0, now active */
	int active = remappr_config_store_active_index(&store);

	/* Corrupt the active slot's body so its CRC fails. */
	ram[active][REMAPPR_BLOB_HEADER_LEN] ^= 0xFF;

	struct remappr_config_store s2;

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	/* Falls back to the other (still valid) slot, version 5. */
	zassert_not_equal(remappr_config_store_active_index(&s2), active);
	zassert_equal(s2.active_version, 5);
}

/* Regression: a rejected COMMIT must leave the ACTIVE blob in scratch. commit()
 * borrows scratch to validate the staged slot; on the invalid path it used to
 * return with the rejected bytes still there, so remappr_config_store_active()
 * (and anything holding a pointer into the live blob, e.g. the in-place
 * autocorrect dictionary) saw the rejected config. */
ZTEST(config_store, test_rejected_commit_keeps_active_bytes)
{
	static uint8_t before[SLOT_SZ];
	const uint8_t *buf;
	size_t len, before_len;
	struct bb b;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_active(&store, &buf, &before_len),
		      REMAPPR_STORE_OK);
	memcpy(before, buf, before_len);

	/* A newer blob with a corrupted body: magic + length pass, CRC fails. */
	build_blob(&b, 9);
	b.buf[REMAPPR_BLOB_HEADER_LEN] ^= 0xFF;
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_stage_write(&store, b.buf, b.len),
		      REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_commit(&store), REMAPPR_STORE_ERR_INVALID);

	zassert_equal(store.active_version, 5, "active unchanged");
	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_OK);
	zassert_equal(len, before_len);
	zassert_mem_equal(buf, before, len, "scratch must still hold the active blob");

	/* Same for a staged slot whose header is garbage (only the header read). */
	(void)remappr_config_store_rollback(&store);
	memset(b.buf, 0x5A, REMAPPR_BLOB_HEADER_LEN);
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_stage_write(&store, b.buf, b.len),
		      REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_commit(&store), REMAPPR_STORE_ERR_INVALID);
	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_OK);
	zassert_mem_equal(buf, before, len, "header must not be clobbered");
}

/* Boot selection where the winner is scanned FIRST and a later slot is corrupt:
 * the failed load of the later slot clobbers scratch, so init must reload the
 * winner (the reload is skipped only when the winner was the last good load). */
ZTEST(config_store, test_init_reloads_winner_after_corrupt_later_slot)
{
	struct remappr_config_store s2;
	const uint8_t *buf;
	size_t len;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	(void)push(5); /* slot 1 (first config lands there) */
	(void)push(6); /* slot 0, active */
	zassert_equal(remappr_config_store_active_index(&store), 0);

	ram[1][REMAPPR_BLOB_HEADER_LEN] ^= 0xFF; /* slot 1 now fails its CRC */
	memset(scratch, 0, sizeof(scratch));

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 6);
	zassert_equal(remappr_config_store_active(&s2, &buf, &len), REMAPPR_STORE_OK);
	zassert_mem_equal(buf, ram[0], len, "scratch must hold the winning slot");
}

ZTEST(config_store, test_wipe_clears_both_slots)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	(void)push(5);
	(void)push(6);
	zassert_true(remappr_config_store_has_active(&store));

	/* Factory reset: no active config remains, in RAM and on the backend. */
	zassert_equal(remappr_config_store_wipe(&store), REMAPPR_STORE_OK);
	zassert_false(remappr_config_store_has_active(&store));
	zassert_equal(remappr_config_store_active_index(&store), -1);

	const uint8_t *buf;
	size_t len;

	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_ERR_NO_ACTIVE);

	/* A fresh store over the same RAM finds nothing — the wipe hit flash. */
	struct remappr_config_store s2;

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_ERR_NO_ACTIVE);
}

ZTEST(config_store, test_wipe_then_reuse)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	(void)push(7);
	zassert_equal(remappr_config_store_wipe(&store), REMAPPR_STORE_OK);

	/* The store stays usable after a wipe: a first config commits again, and
	 * the monotonic guard restarts from a clean slate (version 1 accepted). */
	zassert_equal(push(1), REMAPPR_STORE_OK);
	zassert_true(remappr_config_store_has_active(&store));
	zassert_equal(store.active_version, 1);
}

/* Content gate for the accept tests: refuse odd config_versions (header +8). */
static int reject_odd(void *user, const uint8_t *blob, size_t len, bool staged)
{
	ARG_UNUSED(user);
	ARG_UNUSED(staged);
	zassert_true(len >= REMAPPR_BLOB_HEADER_LEN);
	return (blob[8] & 1U) ? -1 : 0;
}

/* Refuse an odd config_version only when it is being staged. */
static int reject_odd_staged(void *user, const uint8_t *blob, size_t len, bool staged)
{
	return staged ? reject_odd(user, blob, len, staged) : 0;
}

ZTEST(config_store, test_accept_gate_refuses_commit)
{
	wipe();
	(void)remappr_config_store_init_ex(&store, &be, scratch, SLOT_SZ,
					   reject_odd, NULL);
	zassert_equal(push(4), REMAPPR_STORE_OK);
	int active = remappr_config_store_active_index(&store);

	zassert_equal(push(5), REMAPPR_STORE_ERR_INVALID, "gate refuses the blob");
	zassert_equal(store.active_version, 4, "refused blob never activates");
	zassert_equal(remappr_config_store_active_index(&store), active);

	const uint8_t *buf;
	size_t len;

	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_OK);
	zassert_equal(buf[8], 4, "scratch still holds the active blob");
}

ZTEST(config_store, test_accept_gate_refuses_validate)
{
	struct bb b;

	wipe();
	(void)remappr_config_store_init_ex(&store, &be, scratch, SLOT_SZ,
					   reject_odd, NULL);
	build_blob(&b, 7);
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_stage_write(&store, b.buf, b.len),
		      REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_validate_staged(&store),
		      REMAPPR_STORE_ERR_INVALID);
	zassert_equal(remappr_config_store_rollback(&store), REMAPPR_STORE_OK);
	zassert_false(remappr_config_store_has_active(&store));
}

/* A gate that refuses only new configs: a stored one it would refuse as a new
 * push still becomes active at init, and a refused commit reloads it. */
ZTEST(config_store, test_accept_gate_sees_staged)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK); /* ungated */

	zassert_equal(remappr_config_store_init_ex(&store, &be, scratch, SLOT_SZ,
						   reject_odd_staged, NULL),
		      REMAPPR_STORE_OK);
	zassert_equal(store.active_version, 5, "a stored slot is not a push");
	zassert_equal(push(7), REMAPPR_STORE_ERR_INVALID, "a staged one is");
	zassert_equal(store.active_version, 5);
	zassert_equal(push(8), REMAPPR_STORE_OK);
	zassert_equal(store.active_version, 8);
}

ZTEST(config_store, test_accept_gate_skips_slot_at_init)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(4), REMAPPR_STORE_OK);
	zassert_equal(push(5), REMAPPR_STORE_OK); /* ungated: 5 is active */

	zassert_equal(remappr_config_store_init_ex(&store, &be, scratch, SLOT_SZ,
						   reject_odd, NULL),
		      REMAPPR_STORE_OK);
	zassert_equal(store.active_version, 4, "falls back to the accepted slot");

	const uint8_t *buf;
	size_t len;

	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_OK);
	zassert_equal(buf[8], 4);
}

/* ---- commit marker, revert, no-active staging (audit 2026-11 #68-#71) ---- */

/* Stage a blob without committing it (the host unplugs before COMMIT). */
static void stage_only(uint32_t ver)
{
	struct bb b;

	build_blob(&b, ver);
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_stage_write(&store, b.buf, b.len),
		      REMAPPR_STORE_OK);
}

/* Write a valid blob straight into a slot with no commit marker, as firmware
 * older than the marker left it. */
static void legacy_slot(uint8_t slot, uint32_t ver)
{
	struct bb b;

	build_blob(&b, ver);
	memset(ram[slot], 0xFF, SLOT_SZ);
	memcpy(ram[slot], b.buf, b.len);
}

ZTEST(config_store, test_uncommitted_stage_never_activates)
{
	struct remappr_config_store s2;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	stage_only(6); /* valid blob, newer, but never committed */

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 5, "the committed config wins at boot");
}

ZTEST(config_store, test_rollback_erases_stage)
{
	struct remappr_config_store s2;
	uint8_t staged;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	stage_only(6);
	staged = (uint8_t)store.stage_slot;
	zassert_equal(remappr_config_store_rollback(&store), REMAPPR_STORE_OK);
	zassert_equal(ram[staged][0], 0xFF, "rolled-back slot is erased");

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 5);
}

ZTEST(config_store, test_legacy_store_picks_highest_and_migrates)
{
	struct remappr_config_store s2;

	wipe();
	legacy_slot(0, 7);
	legacy_slot(1, 8);
	zassert_equal(remappr_config_store_init(&store, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(store.active_version, 8, "no markers: highest version wins");
	zassert_equal(remappr_config_store_active_index(&store), 1);

	/* The winner now carries a marker, so an uncommitted newer stage into the
	 * other slot can no longer beat it. */
	stage_only(9);
	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 8);
}

ZTEST(config_store, test_revert_restores_previous)
{
	struct remappr_config_store s2;
	const uint8_t *buf;
	size_t len;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	zassert_equal(push(6), REMAPPR_STORE_OK);
	int bad = remappr_config_store_active_index(&store);

	zassert_equal(remappr_config_store_revert_commit(&store), REMAPPR_STORE_OK);
	zassert_equal(store.active_version, 5);
	zassert_equal(remappr_config_store_active(&store, &buf, &len),
		      REMAPPR_STORE_OK);
	zassert_equal(buf[8], 5, "scratch holds the previous blob");
	zassert_equal(ram[bad][0], 0xFF, "the reverted slot is erased");
	zassert_equal(remappr_config_store_revert_commit(&store),
		      REMAPPR_STORE_ERR_STATE, "only one revert per commit");

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 5, "the next boot runs the previous config");
}

ZTEST(config_store, test_revert_first_commit_leaves_none)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_revert_commit(&store), REMAPPR_STORE_OK);
	zassert_false(remappr_config_store_has_active(&store));
	zassert_false(remappr_config_store_has_stored_blob(&store));
}

ZTEST(config_store, test_revert_needs_a_commit)
{
	struct remappr_config_store s2;

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(5), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_revert_commit(&s2), REMAPPR_STORE_ERR_STATE,
		      "a boot-loaded config is not revertable");
}

ZTEST(config_store, test_top_version_refused)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(UINT32_MAX), REMAPPR_STORE_ERR_VERSION);
	zassert_false(remappr_config_store_has_active(&store));
	zassert_equal(push(UINT32_MAX - 1U), REMAPPR_STORE_OK);
}

ZTEST(config_store, test_refused_slots_kept_and_older_one_staged)
{
	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(push(3), REMAPPR_STORE_OK); /* slot 1 */
	zassert_equal(push(5), REMAPPR_STORE_OK); /* slot 0 */

	/* A firmware whose gate refuses both: nothing active, blobs still there. */
	zassert_equal(remappr_config_store_init_ex(&store, &be, scratch, SLOT_SZ,
						   reject_odd, NULL),
		      REMAPPR_STORE_ERR_NO_ACTIVE);
	zassert_true(remappr_config_store_has_stored_blob(&store));

	/* A new push overwrites the older refused blob, not the newer one. */
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(store.stage_slot, 1, "older slot (v3) is staged over");
	zassert_not_equal(ram[0][0], 0xFF, "v5 is kept");
}

ZTEST(config_store, test_trailer_reserved)
{
	static uint8_t big[SLOT_SZ];

	wipe();
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	zassert_equal(remappr_config_store_capacity(&store),
		      SLOT_SZ - REMAPPR_CONFIG_STORE_TRAILER_LEN);
	zassert_equal(remappr_config_store_stage_begin(&store), REMAPPR_STORE_OK);
	zassert_equal(remappr_config_store_stage_write(&store, big, SLOT_SZ),
		      REMAPPR_STORE_ERR_SIZE, "the marker's bytes are not blob space");
}

ZTEST_SUITE(config_store, NULL, NULL, NULL, NULL, NULL);
