/*
 * Golden-fixture suite (§21): decode the committed tests/fixtures/basic.bin
 * (compiled from basic.keymap.json by tools/config_compiler) and assert the
 * decoded semantics match the source JSON. The compiler CI asserts the
 * byte-identical .bin; this side asserts the firmware reads it correctly. The
 * wire ABI cannot drift silently.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_blob.h>
#include "golden_basic.h"
#include <zephyr/ztest.h>

static struct remappr_behavior g_behaviors[32];
static struct remappr_behavior g_cells[64];
static struct remappr_combo g_combos[8];
static uint16_t g_combo_pos[32];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = 32,
	.cells = g_cells, .cells_cap = 64,
	.combos = g_combos, .combos_cap = 8,
	.combo_positions = g_combo_pos, .combo_positions_cap = 32,
};

#define U_A 0x04
#define U_Q 0x14
#define U_SPACE 0x2c
#define U_ESC 0x29
#define U_LEFT 0x50

ZTEST(blob_golden, test_header_validates)
{
	struct remappr_blob_header h;

	zassert_equal(remappr_blob_validate(golden_basic, golden_basic_len, &h),
		      REMAPPR_CONFIG_OK);
	zassert_equal(h.schema_version, 2);
	zassert_equal(h.config_version, 7);
	zassert_equal(h.min_reader_version, REMAPPR_BLOB_READER_VERSION);
}

ZTEST(blob_golden, test_decodes_to_source_semantics)
{
	struct remappr_keymap km;

	zassert_equal(remappr_config_decode_keymap(golden_basic, golden_basic_len,
						   &pools, &km),
		      REMAPPR_CONFIG_OK);

	zassert_equal(km.num_layers, 2);
	zassert_equal(km.num_positions, 6);
	zassert_equal(km.default_tapping_term_ms, 200);
	zassert_equal(km.release_debounce_ms, 5);

	/* base K00 = @homeA: mod-tap balanced, A / LSHIFT, term 200, prior 100. */
	const struct remappr_behavior *home = remappr_keymap_cell(&km, 0, 0);

	zassert_equal(home->type, REMAPPR_BH_MOD_TAP);
	zassert_equal(home->flavor, REMAPPR_TH_BALANCED);
	zassert_equal(home->tap, U_A);
	zassert_equal(home->hold, REMAPPR_MOD_LSHIFT);
	zassert_equal(home->tapping_term_ms, 200);
	zassert_equal(home->require_prior_idle_ms, 100);

	/* base K01 = Q. */
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->type, REMAPPR_BH_KEY);
	zassert_equal(remappr_keymap_cell(&km, 0, 1)->tap, U_Q);

	/* base K03 = @ltNav: layer-tap hold_preferred, SPACE / layer 1. */
	const struct remappr_behavior *lt = remappr_keymap_cell(&km, 0, 3);

	zassert_equal(lt->type, REMAPPR_BH_LAYER_TAP);
	zassert_equal(lt->flavor, REMAPPR_TH_HOLD_PREFERRED);
	zassert_equal(lt->tap, U_SPACE);
	zassert_equal(lt->hold, 1);
	zassert_equal(lt->tapping_term_ms, 180);

	/* base K04 = @osShift: sticky LSHIFT. */
	const struct remappr_behavior *os = remappr_keymap_cell(&km, 0, 4);

	zassert_equal(os->type, REMAPPR_BH_STICKY_MOD);
	zassert_equal(os->hold, REMAPPR_MOD_LSHIFT);

	/* nav K01 = ARROW_LEFT. */
	zassert_equal(remappr_keymap_cell(&km, 1, 1)->tap, U_LEFT);

	/* combo {K01,K02} -> ESC. */
	zassert_equal(km.num_combos, 1);
	zassert_equal(km.combos[0].num_positions, 2);
	zassert_equal(km.combos[0].positions[0], 1);
	zassert_equal(km.combos[0].positions[1], 2);
	zassert_equal(km.combos[0].timeout_ms, 40);
	zassert_equal(km.combos[0].layer, 0); /* layers: ["base"] -> 0 */
	zassert_equal(km.combos[0].output.tap, U_ESC);
}

ZTEST_SUITE(blob_golden, NULL, NULL, NULL, NULL, NULL);
