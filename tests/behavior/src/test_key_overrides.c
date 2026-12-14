/*
 * Key-overrides suite (§43.5 Track B): a global rule table
 * checked on a plain KEY press. A rule maps (trigger usage + held mods, with a
 * negative-mod mask and per-layer gate) to a replacement usage + mods, and can
 * suppress the trigger mods from the report while active.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "test_common.h"
#include <zephyr/ztest.h>

/* pos0 = override trigger (A); pos1 = LSHIFT; pos2 = LCTRL; pos3 = MO(layer1).
 * Two layers so the per-layer gate can be exercised; pos0 = A on both. */
static struct remappr_behavior cells[8];
static struct remappr_key_override ovr[1];
static struct remappr_keymap km;

static void build(uint8_t trig_mods, uint8_t neg_mods, uint8_t supp_mods,
		  uint8_t repl, uint8_t repl_mods, uint16_t layers)
{
	memset(cells, 0, sizeof(cells));
	/* layer 0 */
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_LSHIFT};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_LCTRL};
	cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_MOMENTARY, .hold = 1};
	/* layer 1: A at pos0, rest transparent */
	cells[4] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	cells[5] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cells[6] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};
	cells[7] = (struct remappr_behavior){.type = REMAPPR_BH_TRANS};

	ovr[0] = (struct remappr_key_override){
		.trigger = U_A,
		.trigger_mods = trig_mods,
		.negative_mods = neg_mods,
		.suppressed_mods = supp_mods,
		.replacement = repl,
		.replacement_mods = repl_mods,
		.layers = layers,
	};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 2,
		.num_positions = 4,
		.key_overrides = ovr,
		.num_key_overrides = 1,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* Was `usage` ever down in a report whose modifiers were exactly `mods`? */
static bool cap_key_with_mods(uint8_t usage, uint8_t mods)
{
	for (uint16_t i = 0; i < cap_count(); i++) {
		if (cap_has_key(i, usage) && cap_mods(i) == mods) {
			return true;
		}
	}
	return false;
}

/* ---- basic: shift+A => B, shift suppressed -------------------------------- */

ZTEST(key_overrides, test_basic_override_with_suppression)
{
	build(REMAPPR_MOD_LSHIFT, 0, REMAPPR_MOD_LSHIFT, U_B, 0, 0);
	press(1, MS(0));  /* shift down */
	press(0, MS(10)); /* A pressed while shift held => override to B */

	zassert_true(cap_key_ever(U_B), "override emits B");
	zassert_false(cap_key_ever(U_A), "trigger A suppressed");
	zassert_true(cap_key_with_mods(U_B, 0), "B emitted with shift suppressed");

	release(0, MS(20));
	zassert_false(cap_has_key(cap_count() - 1, U_B), "B released");
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "shift restored after release");
}

/* ---- no mods held => no override, plain A -------------------------------- */

ZTEST(key_overrides, test_no_mods_passthrough)
{
	build(REMAPPR_MOD_LSHIFT, 0, REMAPPR_MOD_LSHIFT, U_B, 0, 0);
	press(0, MS(0)); /* A alone, shift not held */

	zassert_true(cap_key_ever(U_A), "plain A emitted");
	zassert_false(cap_key_ever(U_B), "override must not fire without its mods");
}

/* ---- negative-mod mask blocks the override ------------------------------- */

ZTEST(key_overrides, test_negative_mod_blocks)
{
	build(REMAPPR_MOD_LSHIFT, REMAPPR_MOD_LCTRL, REMAPPR_MOD_LSHIFT, U_B, 0, 0);
	press(2, MS(0));  /* ctrl down (a negative mod) */
	press(1, MS(5));  /* shift down */
	press(0, MS(10)); /* A: shift matches but ctrl blocks => plain A */

	zassert_true(cap_key_ever(U_A), "A passes through when blocked");
	zassert_false(cap_key_ever(U_B), "override blocked by negative mod");
}

/* ---- replacement carries its own mods ------------------------------------ */

ZTEST(key_overrides, test_replacement_adds_mods)
{
	/* shift+A => ctrl+C (replacement_mods=LCTRL), shift suppressed. */
	build(REMAPPR_MOD_LSHIFT, 0, REMAPPR_MOD_LSHIFT, U_C, REMAPPR_MOD_LCTRL, 0);
	press(1, MS(0));
	press(0, MS(10));

	zassert_true(cap_key_with_mods(U_C, REMAPPR_MOD_LCTRL),
		     "C emitted with ctrl, shift suppressed");
	zassert_false(cap_key_ever(U_A), "A suppressed");

	release(0, MS(20));
	zassert_equal(cap_last()[0], REMAPPR_MOD_LSHIFT, "only the held shift remains");
}

/* ---- per-layer gate ------------------------------------------------------ */

ZTEST(key_overrides, test_layer_gate)
{
	/* Enabled only on layer 1 (bit 1). On the base layer it must not fire. */
	build(REMAPPR_MOD_LSHIFT, 0, REMAPPR_MOD_LSHIFT, U_B, 0, (uint16_t)(1U << 1));

	/* Base layer: shift+A => plain A (override gated off). */
	press(1, MS(0));
	press(0, MS(10));
	zassert_true(cap_key_ever(U_A), "base layer: plain A");
	zassert_false(cap_key_ever(U_B), "base layer: override gated off");
	release(0, MS(20));

	/* Hold MO(layer1), then shift+A => B. */
	press(3, MS(30)); /* momentary layer 1 */
	press(0, MS(40));
	zassert_true(cap_key_ever(U_B), "layer 1: override fires");
}

ZTEST_SUITE(key_overrides, NULL, NULL, NULL, NULL, NULL);
