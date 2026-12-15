/*
 * Native fallback (behavior-editing plan §1 button contract): a press whose
 * cell is transparent down to the base runs the input's own control through
 * the native sink, its release follows the press's owner across layer
 * changes, a flush releases it once, and a combo miss replays it once.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

static int downs[4];
static int ups[4];

static void native_cb(void *user, uint16_t pos, bool pressed)
{
	ARG_UNUSED(user);
	if (pos < ARRAY_SIZE(downs)) {
		(pressed ? downs : ups)[pos]++;
	}
}

/* layer 0: pos0 transparent, pos1 A, pos2 &mo 1, pos3 &block
 * layer 1: pos0 B, pos1 transparent, pos2 transparent, pos3 transparent */
static struct remappr_behavior cells[8];
static struct remappr_keymap km;
#if REMAPPR_BEHAVIOR_HAS_COMBOS
static const uint16_t combo_pos[] = {0, 1};
static struct remappr_combo combos[1];
#endif

static void build(bool with_combo)
{
	const struct remappr_behavior trans = {.type = REMAPPR_BH_TRANS};

	cells[0] = trans;
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_NONE};
	cells[4] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	cells[5] = trans;
	cells[6] = trans;
	cells[7] = trans;
	km = (struct remappr_keymap){
		.cells = cells, .num_layers = 2, .num_positions = 4,
		.default_tapping_term_ms = 200,
	};
#if REMAPPR_BEHAVIOR_HAS_COMBOS
	if (with_combo) {
		combos[0] = (struct remappr_combo){
			.positions = combo_pos, .num_positions = 2, .timeout_ms = 50,
			.layer = REMAPPR_COMBO_ANY_LAYER,
			.output = {.type = REMAPPR_BH_KEY, .tap = U_X},
		};
		km.combos = combos;
		km.num_combos = 1;
	}
#else
	ARG_UNUSED(with_combo);
#endif
	memset(downs, 0, sizeof(downs));
	memset(ups, 0, sizeof(ups));
	eng_start(&km);
	remappr_engine_set_native_cb(&g_eng, native_cb, NULL);
}

ZTEST(native_fallback, test_transparent_base_runs_native)
{
	build(false);
	press(0, MS(0));
	zassert_equal(downs[0], 1, "native press");
	release(0, MS(10));
	zassert_equal(ups[0], 1, "native release");
	zassert_false(cap_key_ever(U_A) || cap_key_ever(U_B), "no key emitted");
}

ZTEST(native_fallback, test_block_consumes_and_keys_stay_engine)
{
	build(false);
	press(3, MS(0)); /* &block: intentionally disabled, never native */
	release(3, MS(5));
	press(1, MS(10));
	release(1, MS(20));
	zassert_equal(downs[3] + ups[3] + downs[1] + ups[1], 0, "no native edge");
	zassert_true(cap_key_ever(U_A), "A from the engine");
}

ZTEST(native_fallback, test_layer_binding_shadows_native)
{
	build(false);
	press(2, MS(0)); /* &mo 1 */
	press(0, MS(10));
	release(0, MS(20));
	release(2, MS(30));
	zassert_equal(downs[0], 0, "layer 1 binds pos0");
	zassert_true(cap_key_ever(U_B), "B from layer 1");
}

ZTEST(native_fallback, test_release_follows_press_owner)
{
	build(false);
	press(0, MS(0)); /* native on the base */
	press(2, MS(10)); /* layer 1 now binds pos0 to B */
	release(0, MS(20));
	zassert_equal(ups[0], 1, "released through the native owner");
	zassert_false(cap_key_ever(U_B), "no B from the release");
	release(2, MS(30));
}

ZTEST(native_fallback, test_quiesce_releases_native_once)
{
	build(false);
	press(0, MS(0));
	remappr_engine_quiesce(&g_eng);
	zassert_equal(ups[0], 1, "flush releases native");
	release(0, MS(10));
	zassert_equal(ups[0], 1, "the later physical release adds nothing");
}

ZTEST(native_fallback, test_combo_miss_replays_native_once)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_COMBOS);
	build(true);
	press(0, MS(0));
	zassert_equal(downs[0], 0, "held back while the combo may form");
	tick(MS(60)); /* window over: replay as a plain press */
	zassert_equal(downs[0], 1, "native exactly once");
	release(0, MS(70));
	zassert_equal(ups[0], 1, "released once");
	zassert_false(cap_key_ever(U_X), "no combo");
}

ZTEST(native_fallback, test_combo_hit_suppresses_native)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_COMBOS);
	build(true);
	press(0, MS(0));
	press(1, MS(10));
	release(0, MS(20));
	release(1, MS(25));
	zassert_equal(downs[0] + ups[0], 0, "native never ran");
	zassert_true(cap_key_ever(U_X), "combo fired");
}

ZTEST_SUITE(native_fallback, NULL, NULL, NULL, NULL, NULL);
