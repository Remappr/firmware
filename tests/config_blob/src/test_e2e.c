/*
 * End-to-end: a binary blob decoded by lib/config_blob drives the lib/behavior
 * engine and produces the expected HID output. Proves the decode → engine seam
 * that M3 runtime remap depends on.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <remappr/behavior.h>
#include <zephyr/ztest.h>

#define U_A 0x04
#define U_B 0x05
#define U_C 0x06

static struct remappr_behavior g_behaviors[8];
static struct remappr_behavior g_cells[16];
static struct remappr_combo g_combos[4];
static uint16_t g_combo_pos[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = 8,
	.cells = g_cells, .cells_cap = 16,
	.combos = g_combos, .combos_cap = 4,
	.combo_positions = g_combo_pos, .combo_positions_cap = 16,
};

static struct remappr_pos_state eng_pos[REMAPPR_BEHAVIOR_POSITIONS_MAX];
static struct remappr_engine eng;
static uint8_t last_report[REMAPPR_KBD_NKRO_LEN];

static void report_cb(void *user, const struct remappr_kbd_state *st)
{
	ARG_UNUSED(user);
	remappr_kbd_build_nkro(st, last_report);
}

static bool key_down(uint8_t usage)
{
	return (last_report[1 + (usage >> 3)] & (1U << (usage & 0x7))) != 0;
}

/* pos0 = MOD_TAP(C / LSHIFT, hold_preferred), pos1 = A, pos2 = B. */
static void build_blob(struct bb *b)
{
	static const uint16_t binds[3] = {0, 1, 2};

	bb_init(b);
	bb_layer(b, 1, 3, 200, 0);
	bb_behaviors_begin(b, 3);
	bb_behavior(b, REMAPPR_BH_MOD_TAP, REMAPPR_TH_HOLD_PREFERRED, 0, U_C,
		    REMAPPR_MOD_LSHIFT, 200, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_B, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 3);
	bb_finalize(b, 2, 1, 1);
}

ZTEST(blob_e2e, test_decoded_blob_drives_engine)
{
	struct bb b;
	struct remappr_keymap km;

	build_blob(&b);
	zassert_equal(remappr_config_decode_keymap(b.buf, b.len, &pools, &km),
		      REMAPPR_CONFIG_OK);

	memset(last_report, 0, sizeof(last_report));
	remappr_engine_set_positions(&eng, eng_pos, REMAPPR_BEHAVIOR_POSITIONS_MAX);
	remappr_engine_init(&eng, &km, report_cb, NULL);

	/* Plain key from the decoded keymap. */
	remappr_engine_key(&eng, 1, true, 0);
	zassert_true(key_down(U_A), "decoded KEY A types");
	remappr_engine_key(&eng, 1, false, 1000);
	zassert_false(key_down(U_A), "A released");

	/* Mod-tap hold from the decoded keymap: hold pos0, tap B -> shift+B. */
	remappr_engine_key(&eng, 0, true, 10000);
	remappr_engine_tick(&eng, 230000);        /* term expires -> hold */
	zassert_equal(last_report[0], REMAPPR_MOD_LSHIFT, "shift held");
	remappr_engine_key(&eng, 2, true, 240000);
	zassert_true(key_down(U_B), "B while shifted");
	zassert_equal(last_report[0], REMAPPR_MOD_LSHIFT, "B is shifted");
	remappr_engine_key(&eng, 2, false, 250000);
	remappr_engine_key(&eng, 0, false, 260000);
	zassert_equal(last_report[0], 0, "all released");
}

ZTEST_SUITE(blob_e2e, NULL, NULL, NULL, NULL, NULL);
