/*
 * Engine regression suite: one case per bug fixed in the engine audit, each
 * written so it fails on the old behavior.
 *
 *   - deadlines compared wrap-safely across the u32 µs clock wrap
 *   - a leader sequence releases keys held from before it opened
 *   - a config swap sends the release edge of held media / mouse keys
 *   - one-shot invocations (encoder) finish a tap-hold / paused macro
 *   - a full capture pool runs the overflowing event instead of parking it
 *   - the macro player refuses a key it cannot track (no stuck key)
 *   - a full combo capture flushes instead of dropping the press
 *   - combo outputs beyond KEY / MOMENTARY run through the behavior pipeline
 *   - out-of-range positions are refused, cyclic composites are cut off,
 *     out-of-range layer targets are ignored
 *   - a unicode key pressed mid-playback does not rewrite the playing steps
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_F 0x09
#define U_G 0x0A
#define U_H 0x0B
#define U_I 0x0C
#define RC_VOL_UP 0x00E9

/* Last u32 µs value before the clock wraps (k_uptime_get_32() * 1000). */
#define T_WRAP_END 0xFFFFFFFFU

static struct remappr_behavior rg_cells[16];
static struct remappr_behavior rg_subs[4];
static struct remappr_macro rg_macros[1];
static struct remappr_combo rg_combos[10];
static struct remappr_encoder rg_encoders[1];
static struct remappr_keymap rg_km;

static void km_reset(uint16_t num_positions)
{
	memset(rg_cells, 0, sizeof(rg_cells));
	memset(rg_subs, 0, sizeof(rg_subs));
	memset(rg_combos, 0, sizeof(rg_combos));
	memset(rg_encoders, 0, sizeof(rg_encoders));
	rg_km = (struct remappr_keymap){
		.cells = rg_cells,
		.num_layers = 1,
		.num_positions = num_positions,
		.default_tapping_term_ms = 200,
	};
}

/* ---- side-channel sinks ---------------------------------------------------- */

static uint16_t g_cons_last;
static uint8_t g_cons_calls;
static int8_t g_mouse_down; /* +1 per press edge, -1 per release edge */

static void cons_cb(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	g_cons_last = usage;
	g_cons_calls++;
}

static void mouse_cb(void *user, enum remappr_mouse_op op, uint8_t code,
		     bool pressed)
{
	ARG_UNUSED(user);
	ARG_UNUSED(op);
	ARG_UNUSED(code);
	g_mouse_down += pressed ? 1 : -1;
}

/* ---- F1: wrap-safe deadlines ----------------------------------------------- */

ZTEST(engine_regressions, test_deferred_release_fires_across_clock_wrap)
{
	km_reset(1);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	rg_km.release_debounce_ms = 5;
	eng_start(&rg_km);

	/* Deadline lands just before the wrap; the next tick is after it. */
	press(0, T_WRAP_END - MS(20));
	release(0, T_WRAP_END - MS(10));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "release still deferred");

	tick(MS(1)); /* the clock has wrapped */
	zassert_false(cap_has_key(cap_count() - 1, U_A),
		      "a deadline armed before the wrap still fires after it");
	zassert_equal(g_eng.release_pending_count, 0, "nothing left pending");
}

ZTEST(engine_regressions, test_tap_hold_term_spanning_wrap_is_not_premature)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	km_reset(1);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOD_TAP,
						.flavor = REMAPPR_TH_TAP_PREFERRED,
						.tap = U_A,
						.hold = REMAPPR_MOD_LSHIFT};
	eng_start(&rg_km);

	/* Term (200 ms) ends after the wrap: the deadline value is tiny. */
	press(0, T_WRAP_END - MS(50));
	tick(T_WRAP_END - MS(40)); /* still well inside the term */
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT),
		      "a wrapped deadline must not read as already due");

	release(0, MS(50)); /* after the wrap, ~100 ms after the press */
	zassert_true(cap_key_ever(U_A), "resolved as the tap");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LSHIFT), "never held");
}

/* ---- 1.1: leader keeps releasing pre-held keys ------------------------------- */

ZTEST(engine_regressions, test_leader_releases_a_key_held_before_it)
{
	km_reset(3);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY,
						.tap = U_LSHIFT};
	rg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_LEADER, .tap = 500};
	rg_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_G};
	eng_start(&rg_km);

	press(0, MS(0)); /* Shift down */
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "shift held");
	press(1, MS(10)); /* leader opens */
	release(1, MS(20));
	release(0, MS(30)); /* Shift released while the leader captures */
	zassert_equal(cap_last()[0], 0, "shift released, not stuck");
}

/* ---- 1.2: config swap releases side channels ----------------------------- */

ZTEST(engine_regressions, test_set_keymap_releases_media_and_mouse_keys)
{
	km_reset(2);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_CONSUMER,
						.tap = RC_VOL_UP};
	rg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_MOUSE,
						.tap = REMAPPR_MOUSE_KEY,
						.hold = REMAPPR_MBTN_LEFT};
	eng_start(&rg_km);
	g_cons_last = 0;
	g_cons_calls = 0;
	g_mouse_down = 0;
	remappr_engine_set_consumer_cb(&g_eng, cons_cb, NULL);
	remappr_engine_set_mouse_cb(&g_eng, mouse_cb, NULL);

	press(0, MS(0));
	press(1, MS(5));
	zassert_equal(g_cons_last, RC_VOL_UP, "media key asserted");
	zassert_equal(g_mouse_down, 1, "button down");

	remappr_engine_set_keymap(&g_eng, &rg_km);
	zassert_equal(g_cons_last, 0, "config swap sent the media release");
	zassert_equal(g_mouse_down, 0, "config swap sent the button release");

	/* The physical releases after the swap must not double-release. */
	release(0, MS(50));
	release(1, MS(55));
	zassert_equal(g_cons_calls, 2, "exactly one press and one release");
	zassert_equal(g_mouse_down, 0, "no extra release edge");
}

/* ---- 1.3: one-shot invocations finish deferred behaviors -------------------- */

ZTEST(engine_regressions, test_encoder_mod_tap_does_not_strand_the_mod)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	km_reset(1);
	rg_encoders[0] = (struct remappr_encoder){
		.encoder_index = 0,
		.layer = REMAPPR_ENCODER_ANY_LAYER,
		.cw = {.type = REMAPPR_BH_MOD_TAP, .tap = U_A,
		       .hold = REMAPPR_MOD_LCTRL},
	};
	rg_km.encoders = rg_encoders;
	rg_km.num_encoders = 1;
	eng_start(&rg_km);

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_CW);
	tick(MS(1000)); /* far past the term */
	zassert_true(cap_key_ever(U_A), "the detent taps");
	zassert_false(cap_mods_ever(REMAPPR_MOD_LCTRL), "never resolves as hold");
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	zassert_false(g_eng.pending.active, "no decision left pending");
#endif
	zassert_equal(cap_last()[0], 0, "no mod left held");
}

ZTEST(engine_regressions, test_encoder_macro_pause_for_release_runs_through)
{
	static const struct remappr_macro_step steps[] = {
		{.op = REMAPPR_MACRO_TAP, .arg = U_A},
		{.op = REMAPPR_MACRO_PAUSE_FOR_RELEASE},
		{.op = REMAPPR_MACRO_TAP, .arg = U_B},
	};

	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	km_reset(1);
	rg_macros[0] = (struct remappr_macro){.steps = steps, .num_steps = 3};
	rg_km.macros = rg_macros;
	rg_km.num_macros = 1;
	rg_encoders[0] = (struct remappr_encoder){
		.encoder_index = 0,
		.layer = REMAPPR_ENCODER_ANY_LAYER,
		.cw = {.type = REMAPPR_BH_MACRO, .tap = 0},
	};
	rg_km.encoders = rg_encoders;
	rg_km.num_encoders = 1;
	eng_start(&rg_km);

	remappr_engine_encoder(&g_eng, 0, REMAPPR_ENCODER_DIR_CW);
	zassert_true(cap_key_ever(U_B), "the pause ran through (detent = release)");
#if REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER
	zassert_false(g_eng.mac.active, "the player is free for the next macro");
#endif
}

/* ---- 1.4: capture overflow does not park an event --------------------------- */

ZTEST(engine_regressions, test_capture_overflow_runs_the_overflowing_event)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_TAP_HOLD);
	km_reset(2);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOD_TAP,
						.flavor = REMAPPR_TH_TAP_PREFERRED,
						.tap = U_A,
						.hold = REMAPPR_MOD_LSHIFT,
						.tapping_term_ms = 60000};
	rg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};
	eng_start(&rg_km);

	press(0, MS(0));
	/* 33 taps = 66 events: the 65th overflows the 64-event capture pool. */
	for (uint32_t i = 0; i < 33U; i++) {
		press(1, MS(10 + 4 * i));
		release(1, MS(12 + 4 * i));
	}
#if REMAPPR_BEHAVIOR_HAS_TAP_HOLD
	zassert_equal(g_eng.cap_count, 0, "no event parked behind no decision");
#endif
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B ends up released");
	release(0, MS(500));
	zassert_equal(cap_last()[0], 0, "settles all-up");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "A released");
}

/* ---- 1.5: macro held-key pool overflow ---------------------------------------- */

ZTEST(engine_regressions, test_macro_refuses_a_press_it_cannot_track)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_MACROS);
	static const struct remappr_macro_step steps[] = {
		{.op = REMAPPR_MACRO_PRESS, .arg = U_A},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_B},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_C},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_D},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_E},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_F},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_G},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_H},
		{.op = REMAPPR_MACRO_PRESS, .arg = U_I}, /* 9th: pool holds 8 */
	};

	km_reset(1);
	rg_macros[0] = (struct remappr_macro){.steps = steps,
					      .num_steps = ARRAY_SIZE(steps)};
	rg_km.macros = rg_macros;
	rg_km.num_macros = 1;
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_MACRO, .tap = 0};
	eng_start(&rg_km);

	press(0, MS(0));
	release(0, MS(10));
	zassert_false(cap_key_ever(U_I), "the untrackable press is refused");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "tracked keys released");
}

/* ---- 1.6: combo capture overflow ---------------------------------------------- */

ZTEST(engine_regressions, test_full_combo_capture_flushes_instead_of_dropping)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_COMBOS);
	static const uint16_t pos_pairs[9][2] = {
		{0, 9}, {1, 9}, {2, 9}, {3, 9}, {4, 9}, {5, 9}, {6, 9}, {7, 9}, {8, 9},
	};

	km_reset(10);
	for (uint16_t i = 0; i < 10U; i++) {
		rg_cells[i] = (struct remappr_behavior){.type = REMAPPR_BH_KEY,
							.tap = (uint16_t)(U_A + i)};
	}
	for (uint16_t i = 0; i < 9U; i++) {
		rg_combos[i] = (struct remappr_combo){
			.positions = pos_pairs[i], .num_positions = 2,
			.timeout_ms = 1000, .layer = REMAPPR_COMBO_ANY_LAYER,
			.output = {.type = REMAPPR_BH_KEY, .tap = U_X}};
	}
	rg_km.combos = rg_combos;
	rg_km.num_combos = 9;
	eng_start(&rg_km);

	/* Nine candidate presses, none completing a combo: capture holds 8. */
	for (uint16_t i = 0; i < 9U; i++) {
		press(i, MS(i));
	}
	tick(MS(2000)); /* lapse any re-opened capture window */
	zassert_true(cap_key_ever((uint8_t)(U_A + 8)), "the 9th press is not lost");
	zassert_equal(remappr_engine_get_stats(&g_eng).combo_overflows, 1,
		      "the overflow is counted");
}

/* ---- F5: combo outputs run through the behavior pipeline -------------------- */

ZTEST(engine_regressions, test_combo_outputs_a_chord_and_a_media_key)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_COMBOS);
	static const uint16_t c01[] = {0, 1};
	static const uint16_t c23[] = {2, 3};

	km_reset(4);
	rg_combos[0] = (struct remappr_combo){
		.positions = c01, .num_positions = 2, .timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER,
		.output = {.type = REMAPPR_BH_KEY_MODS, .tap = U_A,
			   .hold = REMAPPR_MOD_LSHIFT}};
	rg_combos[1] = (struct remappr_combo){
		.positions = c23, .num_positions = 2, .timeout_ms = 50,
		.layer = REMAPPR_COMBO_ANY_LAYER,
		.output = {.type = REMAPPR_BH_CONSUMER, .tap = RC_VOL_UP}};
	rg_km.combos = rg_combos;
	rg_km.num_combos = 2;
	eng_start(&rg_km);
	g_cons_last = 0;
	remappr_engine_set_consumer_cb(&g_eng, cons_cb, NULL);

	press(0, MS(0));
	press(1, MS(5));
	zassert_true(cap_has_key(cap_count() - 1, U_A), "chord key down");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "chord mods held");
	release(1, MS(30));
	zassert_equal(cap_last()[0], 0, "mods released with the combo");
	zassert_false(cap_has_key(cap_count() - 1, U_A), "key released");
	release(0, MS(35));

	press(2, MS(100));
	press(3, MS(105));
	zassert_equal(g_cons_last, RC_VOL_UP, "media combo asserts the usage");
	release(2, MS(130));
	zassert_equal(g_cons_last, 0, "and releases it with the combo");
	release(3, MS(135));
}

/* ---- 2.1 / 2.2 / 2.5: hostile config values ---------------------------------- */

ZTEST(engine_regressions, test_out_of_range_position_is_refused)
{
	km_reset(1);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	eng_start(&rg_km);

	press(REMAPPR_BEHAVIOR_POSITIONS_MAX + 5U, MS(0));
	release(REMAPPR_BEHAVIOR_POSITIONS_MAX + 5U, MS(10));
	zassert_equal(remappr_engine_get_stats(&g_eng).dropped_positions, 2,
		      "both edges refused and counted");
	zassert_equal(cap_count(), 0, "nothing emitted");
}

ZTEST(engine_regressions, test_cyclic_mod_morph_is_cut_off)
{
	km_reset(1);
	/* subs[0] is a mod-morph whose unmorphed sub is itself. */
	rg_subs[0] = (struct remappr_behavior){.type = REMAPPR_BH_MOD_MORPH,
					       .sub_index = 0, .sub_count = 2};
	rg_subs[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	rg_cells[0] = rg_subs[0];
	rg_km.subs = rg_subs;
	rg_km.num_subs = 2;
	eng_start(&rg_km);

	press(0, MS(0)); /* would recurse until the stack overflows */
	release(0, MS(10));
	zassert_true(remappr_engine_get_stats(&g_eng).composite_cutoffs >= 1,
		     "the cycle is cut off and counted");
}

ZTEST(engine_regressions, test_out_of_range_layer_target_is_ignored)
{
	km_reset(2);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_TO, .hold = 5};
	rg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	eng_start(&rg_km);

	press(0, MS(0));
	release(0, MS(10));
	zassert_equal(remappr_engine_base_layer(&g_eng), 0, "base layer kept");
	press(1, MS(20));
	zassert_true(cap_key_ever(U_A), "the keyboard still types");
	release(1, MS(30));
}

/* ---- 2.4: a second unicode key mid-playback ----------------------------------- */

ZTEST(engine_regressions, test_unicode_press_during_playback_is_dropped)
{
	SKIP_WITHOUT(REMAPPR_BEHAVIOR_HAS_UNICODE);
	km_reset(2);
	rg_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_UNICODE,
						.tap = 0x00E9};
	rg_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_UNICODE,
						.tap = 0x2603};
	rg_km.macro_default_wait_ms = 10; /* playback spans several ticks */
	eng_start(&rg_km);
	remappr_engine_set_unicode_mode(&g_eng, REMAPPR_UNICODE_LINUX);

	press(0, MS(0));
	release(0, MS(1));
	press(1, MS(2)); /* while 0x00E9 is still playing */
	release(1, MS(3));
	/* The player advances one inter-step gap per tick time. */
	for (uint32_t t = 5U; t <= 500U; t += 5U) {
		tick(MS(t));
	}
#if REMAPPR_BEHAVIOR_HAS_MACRO_PLAYER
	zassert_false(g_eng.mac.active, "playback finished");
#endif

	/* 0x00E9 types 0 0 e 9; none of 0x2603's 2 / 6 / 3 may leak in. */
	zassert_true(cap_key_ever(0x08), "'e' typed");
	zassert_true(cap_key_ever(0x26), "'9' typed");
	zassert_false(cap_key_ever(0x1F), "no '2'");
	zassert_false(cap_key_ever(0x23), "no '6'");
	zassert_false(cap_key_ever(0x20), "no '3'");
}

ZTEST_SUITE(engine_regressions, NULL, NULL, NULL, NULL, NULL);
