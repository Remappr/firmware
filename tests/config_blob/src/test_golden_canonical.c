/*
 * Canonical-pipeline golden suite (§44): decode the byte-exact blob the sibling
 * repo's `remappr` compiler target emits for its "Tiny" fixture and assert the
 * decoded semantics match that JSON. The TS side asserts the identical bytes
 * (remappr.compile.test.ts); this side asserts the firmware reads them. Together
 * they lock the canonical JSON → RMBC → firmware wire end-to-end (§44.6 "done").
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_blob.h>
#include "golden_canonical.h"
#include <zephyr/ztest.h>

static struct remappr_behavior g_behaviors[16];
static struct remappr_behavior g_cells[16];
static struct remappr_combo g_combos[4];
static uint16_t g_combo_pos[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = 16,
	.cells = g_cells, .cells_cap = 16,
	.combos = g_combos, .combos_cap = 4,
	.combo_positions = g_combo_pos, .combo_positions_cap = 16,
};

#define U_A 0x04
#define U_B 0x05
#define U_C 0x06

ZTEST(blob_golden_canonical, test_header_validates)
{
	struct remappr_blob_header h;

	zassert_equal(remappr_blob_validate(golden_canonical,
					    golden_canonical_len, &h),
		      REMAPPR_CONFIG_OK);
	zassert_equal(h.schema_version, 1);
	zassert_equal(h.config_version, 1);
	zassert_equal(h.min_reader_version, REMAPPR_BLOB_READER_VERSION);
}

ZTEST(blob_golden_canonical, test_decodes_to_source_semantics)
{
	struct remappr_keymap km;

	zassert_equal(remappr_config_decode_keymap(golden_canonical,
						   golden_canonical_len,
						   &pools, &km),
		      REMAPPR_CONFIG_OK);

	/* keyboard: 3 keys, 2 layers (base, fn); defaults.tappingTermMs = 200. */
	zassert_equal(km.num_layers, 2);
	zassert_equal(km.num_positions, 3);
	zassert_equal(km.default_tapping_term_ms, 200);
	zassert_equal(km.num_combos, 0);

	/* base = ["A","B","C"] -> three plain keys. */
	zassert_equal(remappr_keymap_cell(&km, 0, 0)->type, REMAPPR_BH_KEY);
	zassert_equal(remappr_keymap_cell(&km, 0, 0)->tap, U_A);
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->tap, U_B);
	zassert_equal(remappr_keymap_cell(&km, 0, 2)->tap, U_C);

	/* fn = [transparent, "A", none]. The "A" cell shares behavior 0 with
	 * base K00 (the encoder de-duplicates identical records). */
	zassert_equal(remappr_keymap_cell(&km, 1, 0)->type, REMAPPR_BH_TRANS);
	zassert_equal(remappr_keymap_cell(&km, 1, 1)->type, REMAPPR_BH_KEY);
	zassert_equal(remappr_keymap_cell(&km, 1, 1)->tap, U_A);
	zassert_equal(remappr_keymap_cell(&km, 1, 2)->type, REMAPPR_BH_NONE);
}

/* Consumer-page (media) cross-check (§44.4): the same bytes the TS compiler
 * emits for ["media.mute", "media.volume_increment"] must decode to two
 * BH_CONSUMER cells carrying the raw Consumer-page usage. */
ZTEST(blob_golden_canonical, test_consumer_decodes_to_bh_consumer)
{
	struct remappr_blob_header h;
	struct remappr_keymap km;

	zassert_equal(remappr_blob_validate(golden_canonical_consumer,
					    golden_canonical_consumer_len, &h),
		      REMAPPR_CONFIG_OK);
	zassert_equal(remappr_config_decode_keymap(golden_canonical_consumer,
						   golden_canonical_consumer_len,
						   &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_layers, 1);
	zassert_equal(km.num_positions, 2);
	zassert_equal(remappr_keymap_cell(&km, 0, 0)->type, REMAPPR_BH_CONSUMER);
	zassert_equal(remappr_keymap_cell(&km, 0, 0)->tap, 0xE2); /* Mute */
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->type, REMAPPR_BH_CONSUMER);
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->tap, 0xE9); /* Volume Inc */
}

/* GD System Control cross-check (§44.4): the same bytes the TS compiler emits
 * for ["sys_ctrl.system_power_down", "sys_ctrl.system_sleep"] must decode to two
 * BH_SYS_CTRL cells carrying the raw GD usage (Power Down 0x81, Sleep 0x82). */
ZTEST(blob_golden_canonical, test_sysctrl_decodes_to_bh_sys_ctrl)
{
	struct remappr_blob_header h;
	struct remappr_keymap km;

	zassert_equal(remappr_blob_validate(golden_canonical_sysctrl,
					    golden_canonical_sysctrl_len, &h),
		      REMAPPR_CONFIG_OK);
	zassert_equal(remappr_config_decode_keymap(golden_canonical_sysctrl,
						   golden_canonical_sysctrl_len,
						   &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_layers, 1);
	zassert_equal(km.num_positions, 2);
	zassert_equal(remappr_keymap_cell(&km, 0, 0)->type, REMAPPR_BH_SYS_CTRL);
	zassert_equal(remappr_keymap_cell(&km, 0, 0)->tap, 0x81); /* Power Down */
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->type, REMAPPR_BH_SYS_CTRL);
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->tap, 0x82); /* Sleep */
}

ZTEST_SUITE(blob_golden_canonical, NULL, NULL, NULL, NULL, NULL);
