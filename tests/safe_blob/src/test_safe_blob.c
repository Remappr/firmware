/*
 * Compiled-in recovery (safe) blob tests (§G, Phase G). The recovery image must
 * pass the SAME final gate a real config takes — structural validate, capability
 * validate on a bare board, keymap decode, and budget — so the safe-mode path
 * can always fall back to it. This is the authoritative guard that the recovery
 * keymap actually types: a stale CRC or a framing slip fails here, not on HW.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/safe_blob.h>
#include <remappr/config_blob.h>
#include <remappr/behavior_table.h>
#include <remappr/capabilities.h>
#include <remappr/resource_budget.h>
#include <zephyr/ztest.h>

/* Bootloader system action lives in the last recovery cell. */
#define SAFE_CELLS (REMAPPR_SAFE_BLOB_NUM_LAYERS * REMAPPR_SAFE_BLOB_NUM_POSITIONS)

ZTEST(safe_blob, test_structurally_valid)
{
	size_t len = 0;
	const uint8_t *blob = remappr_safe_blob(&len);
	struct remappr_blob_header hdr;

	zassert_not_null(blob);
	zassert_true(len > REMAPPR_BLOB_HEADER_LEN);
	zassert_equal(remappr_blob_validate(blob, len, &hdr), REMAPPR_CONFIG_OK);
	zassert_equal(hdr.magic, REMAPPR_BLOB_MAGIC);
}

ZTEST(safe_blob, test_caps_validate_on_bare_board)
{
	/* Recovery must validate on a board with zero capabilities — it can never
	 * be capability-mismatched, which is the whole point of a safe fallback. */
	size_t len = 0;
	const uint8_t *blob = remappr_safe_blob(&len);
	struct remappr_capabilities bare = {.bits = 0U};

	zassert_equal(remappr_caps_validate_blob(blob, len, &bare, NULL),
		      REMAPPR_CONFIG_OK);
}

ZTEST(safe_blob, test_declares_no_personality)
{
	/* The blob carries no TBL_PERSONALITY — recovery is forced by the boot path,
	 * not declared by the image — so decode yields UNKNOWN without erroring. */
	size_t len = 0;
	const uint8_t *blob = remappr_safe_blob(&len);
	enum remappr_personality p = REMAPPR_PERSONALITY_KEYBOARD_NODE;

	zassert_equal(remappr_config_decode_personality(blob, len, &p),
		      REMAPPR_CONFIG_OK);
	zassert_equal(p, REMAPPR_PERSONALITY_UNKNOWN);
}

ZTEST(safe_blob, test_decodes_to_typeable_keymap)
{
	size_t len = 0;
	const uint8_t *blob = remappr_safe_blob(&len);

	struct remappr_behavior behaviors[REMAPPR_SAFE_BLOB_NUM_BEHAVIORS];
	struct remappr_behavior cells[SAFE_CELLS];
	struct remappr_config_pools pools = {
		.behaviors     = behaviors,
		.behaviors_cap = REMAPPR_SAFE_BLOB_NUM_BEHAVIORS,
		.cells         = cells,
		.cells_cap     = SAFE_CELLS,
	};
	struct remappr_keymap km;

	zassert_equal(remappr_config_decode_keymap(blob, len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(km.num_layers, REMAPPR_SAFE_BLOB_NUM_LAYERS);
	zassert_equal(km.num_positions, REMAPPR_SAFE_BLOB_NUM_POSITIONS);

	/* First cell types a letter; the last cell jumps to the bootloader so a
	 * host can re-flash from recovery. */
	const struct remappr_behavior *first = remappr_keymap_cell(&km, 0, 0);
	const struct remappr_behavior *last =
		remappr_keymap_cell(&km, 0, REMAPPR_SAFE_BLOB_NUM_POSITIONS - 1);

	zassert_not_null(first);
	zassert_not_null(last);
	zassert_equal(first->type, REMAPPR_BH_KEY);
	zassert_equal(last->type, REMAPPR_BH_SYSTEM);
	zassert_equal(last->tap, REMAPPR_SYS_BOOTLOADER);
}

ZTEST(safe_blob, test_within_budget)
{
	size_t len = 0;
	const uint8_t *blob = remappr_safe_blob(&len);

	struct remappr_behavior behaviors[REMAPPR_SAFE_BLOB_NUM_BEHAVIORS];
	struct remappr_behavior cells[SAFE_CELLS];
	struct remappr_config_pools pools = {
		.behaviors     = behaviors,
		.behaviors_cap = REMAPPR_SAFE_BLOB_NUM_BEHAVIORS,
		.cells         = cells,
		.cells_cap     = SAFE_CELLS,
	};
	struct remappr_keymap km;
	struct remappr_resource_budget budget;

	zassert_equal(remappr_config_decode_keymap(blob, len, &pools, &km),
		      REMAPPR_CONFIG_OK);
	zassert_equal(remappr_budget_check(&km, &pools, &budget), REMAPPR_CONFIG_OK);
	zassert_true(remappr_budget_ok(&budget));
}

ZTEST(safe_blob, test_stable_pointer_and_length)
{
	size_t a = 0, b = 0;
	const uint8_t *p1 = remappr_safe_blob(&a);
	const uint8_t *p2 = remappr_safe_blob(&b);

	zassert_equal_ptr(p1, p2); /* built once; same buffer every call */
	zassert_equal(a, b);
}

ZTEST_SUITE(safe_blob, NULL, NULL, NULL, NULL, NULL);
