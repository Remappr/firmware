/*
 * Generated suite: every package that owns its handlers must leave nothing held
 * after press and release. A latching behavior must clear on a config flush. A
 * behavior the image built out does nothing at all.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

struct stuck_row {
	struct remappr_behavior cell;
	bool latches;
};

static const struct stuck_row stuck_rows[] = {
#include <remappr/behavior_stuck.gen.inc>
};

static struct remappr_behavior stuck_cells[4];
static struct remappr_keymap stuck_km;

static void assert_nothing_held(uint8_t type)
{
	const uint8_t *report = cap_last();

	for (size_t i = 0; i < REMAPPR_KBD_NKRO_LEN; i++) {
		zassert_equal(report[i], 0U, "type %u report byte %zu", type, i);
	}
	zassert_equal(g_eng.held_mods, 0U, "type %u", type);
	zassert_equal(g_eng.layer_depth, 0U, "type %u", type);
	zassert_equal(g_eng.toggled_layers, 0U, "type %u", type);
	zassert_equal(g_eng.base_layer, 0U, "type %u", type);
	zassert_equal(g_eng.sticky_layer, -1, "type %u", type);
	zassert_false(g_eng_pos[0].has_output, "type %u", type);
}

ZTEST(nothing_stuck, test_press_release_leaves_nothing_held)
{
	zassert_true(ARRAY_SIZE(stuck_rows) > 0U);

	for (size_t i = 0; i < ARRAY_SIZE(stuck_rows); i++) {
		const struct stuck_row *row = &stuck_rows[i];

		stuck_cells[0] = row->cell;
		stuck_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_X};
		stuck_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
		stuck_cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
		stuck_km = (struct remappr_keymap){
			.cells = stuck_cells, .num_layers = 2, .num_positions = 2,
			.default_tapping_term_ms = 200,
		};
		eng_start(&stuck_km);
		press(0, MS(0));
		release(0, MS(10));
		tick(MS(1000));
		if (row->latches) {
			remappr_engine_quiesce(&g_eng);
		}
		assert_nothing_held(row->cell.type);
	}
}

/* Each behavior the image built out: a key bound to it does nothing. */
static const struct remappr_behavior excluded_cells[] = {
#include <remappr/behavior_excluded.gen.inc>
	{.type = REMAPPR_BH_NONE}, /* keeps the array non-empty */
};

ZTEST(nothing_stuck, test_excluded_behavior_does_nothing)
{
	for (size_t i = 0; i + 1U < ARRAY_SIZE(excluded_cells); i++) {
		stuck_cells[0] = excluded_cells[i];
		stuck_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_X};
		stuck_km = (struct remappr_keymap){
			.cells = stuck_cells, .num_layers = 1, .num_positions = 2,
			.default_tapping_term_ms = 200,
		};
		eng_start(&stuck_km);
		zassert_false(remappr_behavior_type_present(excluded_cells[i].type));
		press(0, MS(0));
		zassert_false(g_eng_pos[0].has_output, "type %u", excluded_cells[i].type);
		release(0, MS(10));
		tick(MS(1000));
		zassert_equal(cap_count(), 0U, "type %u sent a report", excluded_cells[i].type);
		assert_nothing_held(excluded_cells[i].type);
	}
}

ZTEST_SUITE(nothing_stuck, NULL, NULL, NULL, NULL, NULL);

/* Every behaviors/<name>/test.c registers here: twister only finds suite names
 * declared under this test folder. */
ZTEST_SUITE(behavior_packages, NULL, NULL, NULL, NULL, NULL);
