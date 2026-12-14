/*
 * The macro CALL push check (remappr_config_check_macro_calls): a host's
 * TBL_MACRO may call only a macro of the table, without a cycle and at most
 * REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH calls deep (A calling B is 1). Built at the
 * default depth here and at depth 0 (macros built out) in
 * tests/behavior_families_off, where any call is refused. The decoder loads
 * every one of these blobs, as a stored config must.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over one blob shape

#include <zephyr/ztest.h>

#include <remappr/config_blob.h>

#include "blob_builder.h"

#define U_A   0x04
#define DEPTH REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH
#define NONE  UINT16_MAX

BUILD_ASSERT(DEPTH + 2 <= 8, "chain() holds 8 macros");

static struct remappr_behavior g_behaviors[2];
static struct remappr_behavior g_cells[4];
static struct remappr_macro g_macros[8];
static struct remappr_macro_step g_macro_steps[16];

static const struct remappr_config_pools pools = {
	.behaviors = g_behaviors, .behaviors_cap = ARRAY_SIZE(g_behaviors),
	.cells = g_cells, .cells_cap = ARRAY_SIZE(g_cells),
	.macros = g_macros, .macros_cap = ARRAY_SIZE(g_macros),
	.macro_steps = g_macro_steps, .macro_steps_cap = ARRAY_SIZE(g_macro_steps),
};

static struct bb g_b;

/* A 2x2 keymap of KEY cells, then @p n macros (TBL_MACRO v@p ver): macro i
 * taps A and, when calls[i] != NONE, calls macro calls[i]. */
static void blob(uint16_t ver, const uint16_t *calls, uint16_t n)
{
	static const uint16_t binds[4] = {0, 0, 0, 0};

	bb_init(&g_b);
	bb_layer(&g_b, 2, 2, 200, 0);
	bb_behaviors_begin(&g_b, 1);
	bb_behavior(&g_b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(&g_b);
	bb_bindings(&g_b, binds, 4);
	if (ver == 2U) {
		bb_macros_begin_v2(&g_b, n);
	} else {
		bb_macros_begin(&g_b, n);
	}
	for (uint16_t i = 0; i < n; i++) {
		const bool call = calls[i] != NONE;

		if (ver == 2U) {
			bb_macro_begin_v2(&g_b, call ? 2 : 1, 0);
		} else {
			bb_macro_begin(&g_b, call ? 2 : 1);
		}
		bb_macro_step(&g_b, REMAPPR_MACRO_TAP, U_A);
		if (call) {
			bb_macro_step(&g_b, REMAPPR_MACRO_CALL, calls[i]);
		}
	}
	bb_macros_end(&g_b);
	bb_finalize(&g_b, 2, 1, 1);
}

/* The check gives @p want; the decoder loads the blob whatever it is. */
static void expect(int want, const char *what)
{
	struct remappr_keymap km;
	uint8_t nested[8];

	zassert_equal(remappr_config_check_macro_calls(g_b.buf, g_b.len, nested,
							ARRAY_SIZE(nested)),
		      want, "check: %s", what);
	zassert_equal(remappr_config_decode_keymap(g_b.buf, g_b.len, &pools, &km),
		      REMAPPR_CONFIG_OK, "decode: %s", what);
}

/* Macro i calls i + 1; the last calls none: n - 1 nested calls. */
static void chain(uint16_t ver, uint16_t n)
{
	uint16_t calls[8];

	for (uint16_t i = 0; i < n; i++) {
		calls[i] = (i + 1U < n) ? (uint16_t)(i + 1U) : NONE;
	}
	blob(ver, calls, n);
}

ZTEST(macro_call_check, test_no_calls_pass)
{
	static const uint16_t calls[] = {NONE, NONE};

	blob(1, calls, ARRAY_SIZE(calls));
	expect(REMAPPR_CONFIG_OK, "plain macros");
	bb_init(&g_b);
	bb_finalize(&g_b, 2, 1, 1);
	zassert_equal(remappr_config_check_macro_calls(g_b.buf, g_b.len, NULL, 0),
		      REMAPPR_CONFIG_OK, "no TBL_MACRO");
}

ZTEST(macro_call_check, test_depth_limit)
{
	/* DEPTH nested calls (DEPTH + 1 macros) pass; one more is refused. With
	 * calls built out (DEPTH 0) the chain of one macro has none. */
	for (uint16_t ver = 1; ver <= 2; ver++) {
		chain(ver, DEPTH + 1);
		expect(REMAPPR_CONFIG_OK, "at the limit");
		chain(ver, DEPTH + 2);
		expect(REMAPPR_CONFIG_ERR_REFERENCE, "one past the limit");
	}
}

ZTEST(macro_call_check, test_cycle_is_refused)
{
	static const uint16_t self[] = {0};
	static const uint16_t loop[] = {1, 2, 0};
	static const uint16_t tail[] = {1, 2, 1}; /* 0 -> 1 -> 2 -> 1 */

	blob(1, self, ARRAY_SIZE(self));
	expect(REMAPPR_CONFIG_ERR_REFERENCE, "self call");
	blob(2, loop, ARRAY_SIZE(loop));
	expect(REMAPPR_CONFIG_ERR_REFERENCE, "three-macro cycle");
	blob(1, tail, ARRAY_SIZE(tail));
	expect(REMAPPR_CONFIG_ERR_REFERENCE, "cycle below the first macro");
}

ZTEST(macro_call_check, test_call_past_the_end_is_refused)
{
	static const uint16_t calls[] = {2, NONE};

	blob(1, calls, ARRAY_SIZE(calls));
	expect(REMAPPR_CONFIG_ERR_REFERENCE, "index 2 of 2 macros");
}

ZTEST(macro_call_check, test_more_macros_than_scratch)
{
	uint8_t nested[1];

	chain(1, 2);
	zassert_equal(remappr_config_check_macro_calls(g_b.buf, g_b.len, nested, 1),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST_SUITE(macro_call_check, NULL, NULL, NULL, NULL, NULL);
