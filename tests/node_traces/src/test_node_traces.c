/*
 * The input scripts of a keyboard (README.md). Each has a golden file of the
 * same name. A script names positions, configs and time only, so it runs
 * unchanged on any runtime behind the same inputs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/action.h>
#include <remappr/behavior_table.h>
#include <remappr/config_blob.h>
#include <remappr/haptic.h>
#include <remappr/rgb.h>

#include "trace.h"

/* ---- configs --------------------------------------------------------------- */

#define KEYS   17U
#define LAYERS 4U

/* A key left out types the letter of its position on layer 0 (0 = a, 16 = q)
 * and passes to the layer below on the others. */
struct cell {
	uint8_t type;
	uint8_t flavor;
	uint8_t flags;
	uint8_t subs;
	uint16_t tap;
	uint16_t hold;
	uint16_t term;
	uint16_t quick;
	uint16_t prior;
	uint16_t sub;
};

#define USAGE(c)  (0x04U + (c) - 'a')
#define KEY(u)    {.type = REMAPPR_BH_KEY, .tap = (u)}
#define BLOCK     {.type = REMAPPR_BH_NONE, .tap = 1U}
#define LSHIFT    0xE1U
#define LCTRL     0xE0U
#define ENTER     0x28U
#define SPACE     0x2CU
#define ANY_LAYER 0xFFU
#define UNBOUND   0xFFFFU

/* Behaviors besides the cells: the index of the n-th. */
#define EXTRA(n) (LAYERS * KEYS + (n))

static void put_cell(struct bb *b, const struct cell *c)
{
	bb_behavior_ex(b, c->type, c->flavor, c->flags, c->tap, c->hold, c->term, c->quick,
		       c->prior, c->sub, c->subs);
}

static void put_keymap(struct bb *b, const struct cell cells[LAYERS][KEYS],
		       const struct cell *extra, uint16_t num_extra)
{
	/* Term, release debounce, press debounce, the matrix's two, caps word
	 * idle, sticky release, macro wait and tap, matrix poll, mouse key step
	 * and wheel step; then the unicode mode. */
	static const uint16_t timing[] = {200, 5, 0, 0, 0, 1500, 1000, 10, 10, 0, 0, 0};
	uint16_t idx[LAYERS * KEYS];

	bb_table_begin(b, REMAPPR_TBL_LAYER, 1);
	bb_put16(b, LAYERS);
	bb_put16(b, KEYS);
	for (size_t i = 0U; i < ARRAY_SIZE(timing); i++) {
		bb_put16(b, timing[i]);
	}
	bb_put16(b, 0U);
	bb_table_end(b);

	(void)bb_behaviors_begin(b, LAYERS * KEYS + num_extra);
	for (uint16_t i = 0U; i < LAYERS * KEYS; i++) {
		struct cell c = cells[i / KEYS][i % KEYS];

		if (c.type == 0U && c.tap == 0U) {
			c.type = (i < KEYS) ? REMAPPR_BH_KEY : REMAPPR_BH_TRANS;
			c.tap = (i < KEYS) ? USAGE('a') + i : 0U;
		} else if (c.type == 0U) {
			c.tap = 0U; /* BLOCK */
		}
		put_cell(b, &c);
		idx[i] = i;
	}
	for (uint16_t i = 0U; i < num_extra; i++) {
		put_cell(b, &extra[i]);
	}
	bb_behaviors_end(b);
	bb_bindings(b, idx, ARRAY_SIZE(idx));
}

static void put_subs(struct bb *b, const struct cell *subs, uint16_t n)
{
	bb_subs_begin(b, n);
	for (uint16_t i = 0U; i < n; i++) {
		put_cell(b, &subs[i]);
	}
	bb_subs_end(b);
}

/* One steady color, so that the LEDs say nothing until something changes. */
static void put_light(struct bb *b, uint8_t hue)
{
	bb_table_begin(b, REMAPPR_TBL_LIGHTING, 1);
	bb_put8(b, 1);
	bb_put8(b, REMAPPR_LIGHT_UNDERGLOW);
	bb_put8(b, REMAPPR_RGB_SOLID);
	bb_put8(b, hue);
	bb_put8(b, 255);
	bb_put8(b, 128);
	bb_put8(b, 0);
	bb_table_end(b);
}

#define PUT(b, cells) (put_keymap(b, cells, NULL, 0U), put_light(b, 0U))

/* ---- keys -------------------------------------------------------------------- */

static void cfg_plain(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] = {[12] = KEY(LSHIFT), [13] = KEY(LCTRL), [14] = KEY(0xE6), [15] = KEY(SPACE)},
	};

	PUT(b, cells);
}

TRACE(plain_keys, cfg_plain)
{
	show_view();
	tap(0, 30);
	tap(16, 30);
	note("a roll");
	down(1);
	wait(20);
	down(2);
	wait(20);
	up(1);
	wait(20);
	up(2);
	wait(50);
	note("modifiers, alone and with keys");
	tap(12, 30);
	down(12);
	wait(20);
	down(13);
	wait(20);
	tap(0, 20);
	up(12);
	wait(20);
	tap(15, 20);
	up(13);
	wait(50);
	note("a chord in one instant, down and up");
	down(3);
	down(4);
	down(14);
	wait(30);
	up(4);
	up(14);
	up(3);
	wait(50);
	note("a bounce: up and down again within the release debounce");
	down(5);
	wait(20);
	up(5);
	wait(2);
	down(5);
	wait(20);
	up(5);
	wait(50);
	note("the shortest tap");
	down(6);
	wait(1);
	up(6);
	wait(50);
	note("down twice, up twice");
	down(7);
	wait(10);
	down(7);
	wait(10);
	up(7);
	wait(20);
	up(7);
}

TRACE(rollover, cfg_plain)
{
	for (uint16_t i = 0U; i < 12U; i++) {
		down(i);
		wait(3);
	}
	wait(100);
	for (uint16_t i = 0U; i < 12U; i += 2U) {
		up(i);
		wait(3);
	}
	for (uint16_t i = 1U; i < 12U; i += 2U) {
		up(i);
	}
	wait(50);
	note("twelve keys in one instant");
	for (uint16_t i = 0U; i < 12U; i++) {
		down(i);
	}
	wait(50);
	for (uint16_t i = 0U; i < 12U; i++) {
		up(i);
	}
}

/* The queue between the inputs and the loop holds CONFIG_REMAPPR_KB_EVENT_QUEUE_DEPTH
 * events. Everything here comes in one instant, before the loop runs. */
TRACE(full_queue, cfg_plain)
{
	down(0);
	wait(20);
	note("sixteen taps, then a release and a tap that find no room");
	for (uint16_t i = 1U; i <= 16U; i++) {
		down(i);
		up(i);
	}
	up(0);
	down(5);
	up(5);
	wait(50);
	note("a lost release, and the key is down again before the loop runs");
	down(0);
	wait(20);
	for (uint16_t i = 1U; i <= 16U; i++) {
		down(i);
		up(i);
	}
	up(0);
	down(0);
	wait(50);
	up(0);
	wait(50);
	note("every key still works");
	for (uint16_t i = 0U; i <= 16U; i++) {
		tap(i, 10);
	}
}

/* ---- layers ------------------------------------------------------------------ */

static void cfg_layers(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[1] = {.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 1},
				[2] = {.type = REMAPPR_BH_TO, .hold = 2},
				[3] = {.type = REMAPPR_BH_LAYER_TAP, .tap = USAGE('d'), .hold = 1},
				[4] = {.type = REMAPPR_BH_LAYER_MOD,
				       .tap = REMAPPR_MOD_LALT,
				       .hold = 1},
				[5] = {.type = REMAPPR_BH_LAYER_TAP_TOGGLE, .hold = 1},
				[6] = {.type = REMAPPR_BH_STICKY_LAYER, .hold = 1},
				[7] = {.type = REMAPPR_BH_MOMENTARY, .hold = 2},
			},
		[1] =
			{
				[8] = KEY(0x1E),
				[9] = BLOCK,
				[11] = {.type = REMAPPR_BH_LAYER_LOCK},
				[12] = {.type = REMAPPR_BH_MOMENTARY, .hold = 3},
			},
		[2] =
			{
				[2] = {.type = REMAPPR_BH_TO, .hold = 0},
				[8] = KEY(0x1F),
				[9] = KEY(0x20),
			},
		[3] = {[8] = KEY(0x21)},
	};

	PUT(b, cells);
}

/* What the active layer makes of keys 8 (own on each), 9 (blocked on 1) and
 * 10 (passes down everywhere). */
static void probe(void)
{
	tap(8, 10);
	tap(9, 10);
	tap(10, 10);
}

TRACE(layers, cfg_layers)
{
	probe();
	note("momentary, and one from inside the other");
	down(0);
	wait(20);
	probe();
	down(12);
	wait(20);
	probe();
	up(0);
	wait(20);
	probe();
	up(12);
	wait(20);
	probe();
	note("two momentary layers, released first in, first out");
	down(0);
	wait(20);
	down(7);
	wait(20);
	probe();
	up(0);
	wait(20);
	probe();
	up(7);
	wait(20);
	note("toggle on, off");
	tap(1, 20);
	probe();
	tap(1, 20);
	probe();
	note("switch the base to 2 and back");
	tap(2, 20);
	probe();
	tap(2, 20);
	probe();
	note("layer-tap: tap, hold");
	tap(3, 20);
	down(3);
	wait(250);
	probe();
	up(3);
	wait(20);
	note("layer with a modifier");
	down(4);
	wait(20);
	probe();
	up(4);
	wait(20);
	note("tap-toggle: tap on, tap off, hold");
	tap(5, 20);
	probe();
	tap(5, 20);
	probe();
	down(5);
	wait(250);
	probe();
	up(5);
	wait(20);
	probe();
	note("sticky layer: one key, then a timeout");
	tap(6, 20);
	probe();
	tap(6, 20);
	wait(1100);
	probe();
	note("lock the held layer, and unlock it");
	down(0);
	wait(20);
	tap(11, 20);
	up(0);
	wait(20);
	probe();
	tap(11, 20);
	probe();
	note("the app sets the base layer, to one that is there and one that is not");
	set_layer(2);
	probe();
	set_layer(9);
	probe();
	set_layer(0);
	probe();
}

TRACE(held_across_layers, cfg_layers)
{
	note("a key held while its layer goes and comes");
	down(8);
	wait(20);
	down(0);
	wait(20);
	up(8);
	wait(20);
	down(8);
	wait(20);
	up(0);
	wait(20);
	up(8);
	wait(20);
	note("held across a base switch by key and by the app");
	down(8);
	wait(20);
	tap(2, 20);
	up(8);
	wait(20);
	down(8);
	wait(20);
	set_layer(0);
	up(8);
	wait(20);
	note("a layer key and a key in one instant");
	down(0);
	down(8);
	wait(20);
	up(0);
	up(8);
	wait(20);
	note("a layer-tap still undecided when the key comes");
	down(3);
	wait(50);
	down(8);
	wait(50);
	up(3);
	wait(20);
	up(8);
}

static void cfg_conditional(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[1] = {.type = REMAPPR_BH_MOMENTARY, .hold = 2},
				[2] = {.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 1},
			},
		[1] = {[8] = KEY(0x1E)},
		[2] = {[8] = KEY(0x1F)},
		[3] = {[8] = KEY(0x20)},
	};
	static const uint8_t both[] = {1, 2};

	PUT(b, cells);
	bb_conditionals_begin(b, 1);
	bb_conditional(b, both, ARRAY_SIZE(both), 3);
	bb_conditionals_end(b);
}

TRACE(conditional_layers, cfg_conditional)
{
	down(0);
	wait(20);
	tap(8, 10);
	down(1);
	wait(20);
	tap(8, 10);
	down(8);
	wait(20);
	up(0);
	wait(20);
	up(8);
	wait(20);
	tap(8, 10);
	up(1);
	wait(20);
	tap(8, 10);
	note("one of the two by a toggle");
	tap(2, 20);
	down(1);
	wait(20);
	tap(8, 10);
	tap(2, 20);
	tap(8, 10);
	up(1);
	wait(20);
	tap(8, 10);
}

/* ---- tap-hold ----------------------------------------------------------------- */

#define MOD_TAP(c, how, ...)                                                                       \
	{.type = REMAPPR_BH_MOD_TAP,                                                               \
	 .tap = USAGE(c),                                                                          \
	 .hold = REMAPPR_MOD_LSHIFT,                                                               \
	 .flavor = how,                                                                            \
	 __VA_ARGS__}

static void cfg_tap_hold(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = MOD_TAP('a', REMAPPR_TH_HOLD_PREFERRED),
				[1] = MOD_TAP('b', REMAPPR_TH_BALANCED),
				[2] = MOD_TAP('c', REMAPPR_TH_TAP_PREFERRED),
				[3] = MOD_TAP('d', REMAPPR_TH_TAP_UNLESS_INTR),
				[4] = MOD_TAP('e', REMAPPR_TH_BALANCED,
					      .flags = REMAPPR_BHF_RETRO_TAP),
				[5] = MOD_TAP('f', REMAPPR_TH_BALANCED,
					      .flags = REMAPPR_BHF_HOLD_WHILE_UNDECIDED),
				[6] = MOD_TAP('g', REMAPPR_TH_BALANCED, .quick = 150),
				[7] = MOD_TAP('h', REMAPPR_TH_HOLD_PREFERRED, .prior = 100),
				[8] = MOD_TAP('i', REMAPPR_TH_HOLD_PREFERRED, .term = 80),
				[9] = MOD_TAP('j', REMAPPR_TH_HOLD_PREFERRED,
					      .flags = REMAPPR_BHF_HOLD_TRIGGER_ON_RELEASE),
				[10] = {.type = REMAPPR_BH_AUTO_SHIFT,
					.tap = USAGE('k'),
					.hold = REMAPPR_MOD_LSHIFT,
					.flavor = REMAPPR_TH_TAP_PREFERRED},
				[11] = {.type = REMAPPR_BH_TUNE_TERM, .tap = 100},
				[12] = {.type = REMAPPR_BH_TUNE_TERM, .tap = 0},
			},
	};
	static const uint16_t far_side[] = {15};

	PUT(b, cells);
	bb_poshold_begin(b, 1);
	bb_poshold(b, 9, far_side, ARRAY_SIZE(far_side));
	bb_poshold_end(b);
}

/* Every way a tap-hold key is decided, against plain keys 14 and 15. */
static void decide(uint16_t pos)
{
	note("tap");
	tap(pos, 50);
	wait(300);
	note("hold alone");
	down(pos);
	wait(250);
	up(pos);
	wait(300);
	note("hold, then a key");
	down(pos);
	wait(250);
	tap(15, 20);
	up(pos);
	wait(300);
	note("a key inside, before the term");
	down(pos);
	wait(40);
	tap(15, 20);
	up(pos);
	wait(300);
	note("a roll, before the term");
	down(pos);
	wait(40);
	down(15);
	wait(20);
	up(pos);
	wait(20);
	up(15);
	wait(300);
	note("a key inside, held past the term");
	down(pos);
	wait(40);
	down(15);
	wait(200);
	up(15);
	wait(20);
	up(pos);
	wait(300);
	note("a key that was down before");
	down(15);
	wait(30);
	down(pos);
	wait(40);
	up(15);
	wait(20);
	up(pos);
	wait(300);
	note("tap, then hold at once");
	tap(pos, 40);
	down(pos);
	wait(300);
	up(pos);
	wait(300);
}

TRACE(tap_hold_hold_preferred, cfg_tap_hold)
{
	decide(0);
}

TRACE(tap_hold_balanced, cfg_tap_hold)
{
	decide(1);
}

TRACE(tap_hold_tap_preferred, cfg_tap_hold)
{
	decide(2);
}

TRACE(tap_hold_unless_interrupted, cfg_tap_hold)
{
	decide(3);
}

TRACE(tap_hold_retro_tap, cfg_tap_hold)
{
	decide(4);
}

TRACE(tap_hold_early_hold, cfg_tap_hold)
{
	decide(5);
}

TRACE(tap_hold_quick_tap, cfg_tap_hold)
{
	decide(6);
	note("the same past the quick-tap time");
	tap(6, 40);
	wait(150);
	down(6);
	wait(300);
	up(6);
}

TRACE(tap_hold_prior_idle, cfg_tap_hold)
{
	decide(7);
	note("in the middle of typing");
	tap(15, 20);
	down(7);
	wait(40);
	tap(14, 20);
	up(7);
}

TRACE(tap_hold_own_term, cfg_tap_hold)
{
	decide(8);
	note("80 ms: a tap at 70 ms, and at 77 ms, with the release debounce past the term");
	down(8);
	wait(70);
	up(8);
	wait(200);
	down(8);
	wait(77);
	up(8);
}

TRACE(tap_hold_positional, cfg_tap_hold)
{
	decide(9);
	note("a key that is not in the list");
	down(9);
	wait(40);
	tap(14, 20);
	up(9);
}

TRACE(tap_hold_auto_shift, cfg_tap_hold)
{
	decide(10);
}

TRACE(tap_hold_several, cfg_tap_hold)
{
	note("two undecided at once");
	down(0);
	wait(20);
	down(1);
	wait(20);
	tap(15, 20);
	up(1);
	wait(20);
	up(0);
	wait(300);
	down(1);
	wait(20);
	down(2);
	wait(250);
	tap(15, 20);
	up(2);
	up(1);
	wait(300);
	note("a burst behind an undecided key");
	down(1);
	wait(10);
	for (uint16_t i = 13U; i < 16U; i++) {
		down(i);
		wait(5);
	}
	for (uint16_t i = 13U; i < 16U; i++) {
		up(i);
		wait(5);
	}
	up(1);
	wait(300);
	note("the term set to 100 ms, and back");
	tap(11, 20);
	down(0);
	wait(150);
	up(0);
	wait(200);
	tap(12, 20);
	down(0);
	wait(150);
	up(0);
}

/* ---- combos, sequences, macros -------------------------------------------------- */

static void cfg_combos(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[8] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[9] = MOD_TAP('j', REMAPPR_TH_BALANCED),
			},
		[2] = {[12] = KEY(0x21)},
	};
	static const struct cell extra[] = {
		KEY(0x1E),
		KEY(0x1F),
		KEY(0x20),
		{.type = REMAPPR_BH_MOMENTARY, .hold = 2},
		{.type = REMAPPR_BH_KEY_MODS, .tap = USAGE('z'), .hold = REMAPPR_MOD_LCTRL},
	};
	static const uint16_t two[] = {0, 1};
	static const uint16_t three[] = {0, 1, 2};
	static const uint16_t on_one[] = {3, 4};
	static const uint16_t layer[] = {4, 5};
	static const uint16_t mods[] = {9, 10};

	put_keymap(b, cells, extra, ARRAY_SIZE(extra));
	put_light(b, 0U);
	bb_combos_begin(b, 5);
	bb_combo(b, two, 2, 50, ANY_LAYER, EXTRA(0));
	bb_combo(b, three, 3, 50, ANY_LAYER, EXTRA(1));
	bb_combo(b, on_one, 2, 50, 1, EXTRA(2));
	bb_combo(b, layer, 2, 30, ANY_LAYER, EXTRA(3));
	bb_combo(b, mods, 2, 50, ANY_LAYER, EXTRA(4));
	bb_combos_end(b);
}

/* Down @p first, @p ms later @p second; up in the same order. */
static void pair(uint16_t first, uint16_t second, uint32_t ms)
{
	down(first);
	wait(ms);
	down(second);
	wait(80);
	up(first);
	wait(20);
	up(second);
	wait(100);
}

TRACE(combos, cfg_combos)
{
	note("two keys in time, in either order, and too late");
	pair(0, 1, 10);
	pair(1, 0, 10);
	pair(0, 1, 0);
	pair(0, 1, 60);
	note("three keys");
	down(0);
	wait(10);
	down(1);
	wait(10);
	down(2);
	wait(80);
	up(2);
	up(1);
	wait(10);
	up(0);
	wait(100);
	note("one key alone: tapped, held");
	tap(0, 20);
	wait(100);
	down(0);
	wait(100);
	up(0);
	wait(100);
	note("another key breaks it");
	pair(0, 7, 10);
	note("only on layer 1");
	pair(3, 4, 10);
	down(8);
	wait(20);
	pair(3, 4, 10);
	up(8);
	wait(20);
	note("a combo that is a layer");
	down(4);
	wait(10);
	down(5);
	wait(20);
	tap(12, 20);
	up(4);
	wait(20);
	tap(12, 20);
	up(5);
	wait(100);
	note("a combo with a tap-hold key");
	pair(9, 10, 10);
	pair(9, 11, 10);
	note("that key alone, tapped inside the combo's window");
	tap(9, 20);
	wait(300);
	tap(12, 20);
}

static void cfg_tap_dance(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_TAP_DANCE,
				       .term = 150,
				       .sub = 0,
				       .subs = 3},
				[1] = {.type = REMAPPR_BH_TAP_DANCE, .sub = 3, .subs = 2},
			},
		[1] = {[8] = KEY(0x1E)},
	};
	static const struct cell subs[] = {
		KEY(0x1E),
		KEY(0x1F),
		KEY(0x20),
		KEY(LSHIFT),
		{.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 1},
	};

	PUT(b, cells);
	put_subs(b, subs, ARRAY_SIZE(subs));
}

TRACE(tap_dance, cfg_tap_dance)
{
	for (int taps = 1; taps <= 4; taps++) {
		for (int i = 0; i < taps; i++) {
			tap(0, 30);
		}
		wait(300);
	}
	note("the last tap held");
	tap(0, 30);
	down(0);
	wait(400);
	up(0);
	wait(300);
	note("another key ends it at once");
	tap(0, 30);
	tap(8, 30);
	wait(300);
	note("a modifier, then a layer");
	down(1);
	wait(300);
	tap(8, 20);
	up(1);
	wait(300);
	tap(1, 30);
	tap(1, 30);
	wait(300);
	tap(8, 20);
}

static void cfg_macros(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_MACRO, .tap = 0},
				[1] = {.type = REMAPPR_BH_MACRO, .tap = 1},
				[2] = {.type = REMAPPR_BH_MACRO, .tap = 2},
				[3] = {.type = REMAPPR_BH_MACRO, .tap = 3},
				[4] = {.type = REMAPPR_BH_MACRO_RECORD, .tap = 0},
				[5] = {.type = REMAPPR_BH_MACRO_PLAY, .tap = 0},
				[6] = {.type = REMAPPR_BH_MACRO_PLAY, .tap = 1},
				[7] = KEY(LSHIFT),
			},
	};

	PUT(b, cells);
	bb_macros_begin(b, 4);
	bb_macro_begin(b, 3); /* 0: xyz */
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('x'));
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('y'));
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('z'));
	bb_macro_begin(b, 6); /* 1: Ctrl+x, 100 ms, y */
	bb_macro_step(b, REMAPPR_MACRO_PRESS, LCTRL);
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('x'));
	bb_macro_step(b, REMAPPR_MACRO_RELEASE, LCTRL);
	bb_macro_step(b, REMAPPR_MACRO_WAIT, 100);
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('y'));
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('y'));
	bb_macro_begin(b, 5); /* 2: w held while the key is, with macro 0 inside */
	bb_macro_step(b, REMAPPR_MACRO_PRESS, USAGE('w'));
	bb_macro_step(b, REMAPPR_MACRO_CALL, 0);
	bb_macro_step(b, REMAPPR_MACRO_PAUSE_FOR_RELEASE, 0);
	bb_macro_step(b, REMAPPR_MACRO_RELEASE, USAGE('w'));
	bb_macro_step(b, REMAPPR_MACRO_TAP, ENTER);
	bb_macro_begin(b, 3); /* 3: two calls, one of them nested */
	bb_macro_step(b, REMAPPR_MACRO_CALL, 1);
	bb_macro_step(b, REMAPPR_MACRO_CALL, 0);
	bb_macro_step(b, REMAPPR_MACRO_TAP, SPACE);
	bb_macros_end(b);
}

TRACE(macros, cfg_macros)
{
	tap(0, 20);
	wait(300);
	note("the key held on past the end");
	down(0);
	wait(300);
	up(0);
	wait(100);
	tap(1, 20);
	wait(400);
	note("a hold inside, released early and late");
	tap(2, 10);
	wait(300);
	down(2);
	wait(400);
	up(2);
	wait(300);
	note("nested");
	tap(3, 20);
	wait(600);
	note("typing and a second macro while one plays");
	down(1);
	wait(30);
	tap(8, 20);
	tap(0, 20);
	up(1);
	wait(500);
	note("with Shift held");
	down(7);
	wait(20);
	tap(0, 20);
	wait(200);
	up(7);
}

TRACE(recorded_macros, cfg_macros)
{
	note("an empty slot");
	tap(5, 20);
	wait(100);
	tap(4, 20);
	tap(8, 20);
	down(7);
	wait(20);
	tap(9, 20);
	up(7);
	wait(20);
	tap(10, 20);
	tap(4, 20);
	wait(100);
	note("play it, twice");
	tap(5, 20);
	wait(300);
	tap(5, 20);
	wait(300);
	tap(6, 20);
}

static void cfg_overrides(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = KEY(LSHIFT),
				[1] = KEY(LCTRL),
				[2] = KEY(0x2A),
				[3] = KEY(0x1E),
				[4] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[5] = {.type = REMAPPR_BH_MOD_MORPH,
				       .hold = REMAPPR_MOD_LSHIFT,
				       .sub = 0,
				       .subs = 2,
				       .flags = REMAPPR_BHF_MORPH_SUPPRESS_MODS},
				[6] = {.type = REMAPPR_BH_MOD_MORPH,
				       .sub = 0,
				       .subs = 2,
				       .hold = REMAPPR_MOD_LSHIFT | REMAPPR_MOD_LCTRL,
				       .flags = REMAPPR_BHF_MORPH_ANY_MOD},
			},
	};
	static const struct cell subs[] = {KEY(0x29), KEY(0x35)};

	PUT(b, cells);
	put_subs(b, subs, ARRAY_SIZE(subs));
	bb_key_overrides_begin(b, 2);
	/* Shift+Backspace is Delete, unless Ctrl is down. */
	bb_key_override(b, 0x2A, REMAPPR_MOD_LSHIFT, REMAPPR_MOD_LCTRL, REMAPPR_MOD_LSHIFT, 0x4C, 0,
			0);
	/* 1 is Alt+2 on layer 1. */
	bb_key_override(b, 0x1E, 0, 0, 0, 0x1F, REMAPPR_MOD_LALT, BIT(1));
	bb_key_overrides_end(b);
}

TRACE(key_overrides, cfg_overrides)
{
	tap(2, 20);
	down(0);
	wait(20);
	tap(2, 20);
	note("Shift goes first");
	down(2);
	wait(20);
	up(0);
	wait(20);
	up(2);
	wait(20);
	note("Ctrl forbids it");
	down(0);
	down(1);
	wait(20);
	tap(2, 20);
	up(1);
	up(0);
	wait(20);
	note("by layer");
	tap(3, 20);
	down(4);
	wait(20);
	tap(3, 20);
	up(4);
	wait(20);
	note("a key that changes with the modifiers, without and with them in the report");
	tap(5, 20);
	tap(6, 20);
	down(0);
	wait(20);
	tap(5, 20);
	tap(6, 20);
	up(0);
	wait(20);
	down(1);
	wait(20);
	tap(5, 20);
	tap(6, 20);
	up(1);
}

static void cfg_leader(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] = {[0] = {.type = REMAPPR_BH_LEADER, .tap = 300}},
	};
	static const struct cell extra[] = {
		KEY(0x1E),
		{.type = REMAPPR_BH_KEY_MODS, .tap = USAGE('s'), .hold = REMAPPR_MOD_LCTRL},
		KEY(0x20),
	};
	static const uint8_t bc[] = {USAGE('b'), USAGE('c')};
	static const uint8_t d[] = {USAGE('d')};
	static const uint8_t bcd[] = {USAGE('b'), USAGE('d'), USAGE('e')};

	put_keymap(b, cells, extra, ARRAY_SIZE(extra));
	put_light(b, 0U);
	bb_leaders_begin(b, 3);
	bb_leader(b, bc, sizeof(bc), EXTRA(0));
	bb_leader(b, d, sizeof(d), EXTRA(1));
	bb_leader(b, bcd, sizeof(bcd), EXTRA(2));
	bb_leaders_end(b);
}

TRACE(leader, cfg_leader)
{
	tap(0, 20);
	tap(1, 20);
	tap(2, 20);
	wait(400);
	tap(0, 20);
	tap(3, 20);
	wait(400);
	tap(0, 20);
	tap(1, 20);
	tap(3, 20);
	tap(4, 20);
	wait(400);
	note("no such sequence");
	tap(0, 20);
	tap(1, 20);
	tap(5, 20);
	tap(2, 20);
	wait(400);
	note("too slow");
	tap(0, 20);
	tap(1, 20);
	wait(350);
	tap(2, 20);
	note("alone");
	tap(0, 20);
	wait(400);
	tap(3, 20);
}

/* ---- one-shot, repeat, locks ------------------------------------------------------ */

static void cfg_one_shot(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_STICKY_MOD, .hold = REMAPPR_MOD_LSHIFT},
				[1] = {.type = REMAPPR_BH_STICKY_MOD,
				       .hold = REMAPPR_MOD_LCTRL,
				       .term = 300},
				[2] = {.type = REMAPPR_BH_STICKY_KEY, .tap = 0x1E},
				[3] = {.type = REMAPPR_BH_STICKY_LAYER, .hold = 1},
				[4] = {.type = REMAPPR_BH_CAPS_WORD},
				[5] = {.type = REMAPPR_BH_KEY_REPEAT},
				[6] = {.type = REMAPPR_BH_ALT_REPEAT},
				[7] = KEY(SPACE),
				[10] = KEY(0x50),
				[11] = KEY(0x2D),
				[12] = KEY(LSHIFT),
				[13] = KEY(0x2A),
			},
		[1] = {[8] = KEY(0x1F)},
	};

	PUT(b, cells);
}

TRACE(sticky_keys, cfg_one_shot)
{
	tap(0, 20);
	tap(8, 20);
	tap(8, 20);
	note("two modifiers, a key, a layer");
	tap(0, 20);
	tap(1, 20);
	tap(8, 20);
	tap(8, 20);
	tap(2, 20);
	tap(8, 20);
	tap(8, 20);
	tap(0, 20);
	tap(3, 20);
	tap(8, 20);
	tap(8, 20);
	note("held like a modifier");
	down(0);
	wait(20);
	tap(8, 20);
	tap(9, 20);
	up(0);
	wait(20);
	tap(8, 20);
	note("two keys rolled after it");
	tap(0, 20);
	down(8);
	wait(20);
	down(9);
	wait(20);
	up(8);
	wait(20);
	up(9);
	wait(20);
	note("its own time, and the config's");
	tap(1, 20);
	wait(350);
	tap(8, 20);
	tap(0, 20);
	wait(1050);
	tap(8, 20);
}

TRACE(caps_word, cfg_one_shot)
{
	tap(4, 20);
	tap(8, 20);
	tap(9, 20);
	tap(11, 20);
	tap(13, 20);
	tap(8, 20);
	note("a space ends it");
	tap(7, 20);
	tap(8, 20);
	note("switched off by hand");
	tap(4, 20);
	tap(8, 20);
	tap(4, 20);
	tap(8, 20);
	note("idle for 1500 ms ends it, 1400 ms does not");
	tap(4, 20);
	tap(8, 20);
	wait(1400);
	tap(8, 20);
	wait(1500);
	tap(8, 20);
}

TRACE(repeat_keys, cfg_one_shot)
{
	note("nothing to repeat yet");
	tap(5, 20);
	tap(8, 20);
	tap(5, 20);
	tap(5, 20);
	note("with the modifier it had");
	down(12);
	wait(20);
	tap(9, 20);
	up(12);
	wait(20);
	tap(5, 20);
	note("the opposite: left is right, a letter has none");
	tap(10, 20);
	tap(6, 20);
	tap(8, 20);
	tap(6, 20);
	note("held");
	down(5);
	wait(300);
	up(5);
}

static void cfg_locks(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_KEY_TOGGLE, .tap = USAGE('w')},
				[1] = {.type = REMAPPR_BH_KEY_TOGGLE, .tap = LSHIFT},
				[2] = {.type = REMAPPR_BH_GUI_LOCK, .tap = REMAPPR_LOCK_TOGGLE},
				[3] = KEY(0xE3),
				[4] = {.type = REMAPPR_BH_SECURE, .tap = REMAPPR_LOCK_ON},
				[5] = {.type = REMAPPR_BH_SECURE, .tap = REMAPPR_LOCK_OFF},
				[6] = {.type = REMAPPR_BH_KEY_MODS,
				       .tap = USAGE('c'),
				       .hold = REMAPPR_MOD_LCTRL | REMAPPR_MOD_LSHIFT},
			},
	};

	PUT(b, cells);
}

TRACE(locks, cfg_locks)
{
	note("a key and a modifier locked down, then up");
	tap(0, 20);
	tap(8, 20);
	tap(1, 20);
	tap(8, 20);
	tap(0, 20);
	tap(1, 20);
	tap(8, 20);
	note("GUI blocked, then not");
	tap(3, 20);
	tap(2, 20);
	tap(3, 20);
	tap(2, 20);
	tap(3, 20);
	note("a chord on one key, and a roll out of it");
	tap(6, 20);
	down(6);
	wait(20);
	down(8);
	wait(20);
	up(6);
	wait(20);
	up(8);
	wait(20);
	note("all input locked, and unlocked, with a key held");
	down(8);
	wait(20);
	tap(4, 20);
	tap(9, 20);
	up(8);
	wait(20);
	tap(5, 20);
	tap(9, 20);
}

/* ---- text --------------------------------------------------------------------------- */

static void cfg_text(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = KEY(USAGE('t')),
				[1] = KEY(USAGE('e')),
				[2] = KEY(USAGE('h')),
				[3] = {.type = REMAPPR_BH_AUTOCORRECT, .tap = REMAPPR_LOCK_TOGGLE},
				[4] = {.type = REMAPPR_BH_UNICODE, .tap = 0x20AC},
				[5] = KEY(SPACE),
			},
	};
	/* "teh" is "the" (tests/autocorrect). */
	static const uint8_t dict[] = {
		0x00, 'h', 'e', 't', 0x00, 0x81, 0x03, 0x03, 't', 'h', 'e', 0x00,
	};

	PUT(b, cells);
	bb_autocorrect(b, dict, sizeof(dict));
}

static void type_teh(void)
{
	tap(0, 20);
	tap(1, 20);
	tap(2, 20);
	wait(300);
	tap(5, 20);
}

TRACE(autocorrect, cfg_text)
{
	type_teh();
	note("off, and on");
	tap(3, 20);
	type_teh();
	tap(3, 20);
	type_teh();
}

/* ---- pointer, media, system --------------------------------------------------------- */

static void cfg_outputs(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_MOUSE,
				       .tap = REMAPPR_MOUSE_KEY,
				       .hold = REMAPPR_MBTN_LEFT},
				[1] = {.type = REMAPPR_BH_MOUSE,
				       .tap = REMAPPR_MOUSE_KEY,
				       .hold = REMAPPR_MBTN_MB5},
				[2] = {.type = REMAPPR_BH_MOUSE,
				       .tap = REMAPPR_MOUSE_MOVE,
				       .hold = REMAPPR_MDIR_RIGHT},
				[3] = {.type = REMAPPR_BH_MOUSE,
				       .tap = REMAPPR_MOUSE_MOVE,
				       .hold = REMAPPR_MDIR_UP},
				[4] = {.type = REMAPPR_BH_MOUSE,
				       .tap = REMAPPR_MOUSE_SCROLL,
				       .hold = REMAPPR_MDIR_UP},
				[5] = {.type = REMAPPR_BH_MOUSE,
				       .tap = REMAPPR_MOUSE_SCROLL,
				       .hold = REMAPPR_MDIR_RIGHT},
				[6] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[8] = {.type = REMAPPR_BH_CONSUMER, .tap = 0xE9},
				[9] = {.type = REMAPPR_BH_CONSUMER, .tap = 0xEA},
				[10] = {.type = REMAPPR_BH_CONSUMER, .tap = 0x192},
				[11] = {.type = REMAPPR_BH_SYS_CTRL, .tap = 0x82},
				[12] = {.type = REMAPPR_BH_SYS_CTRL, .tap = 0x83},
			},
	};
	/* 1.0 up to 10 loop ticks, 2.0 up to 20, then 4.0. */
	static const uint16_t accel[] = {0, 100, 10, 200, 20, 400};

	PUT(b, cells);
	bb_mouse(b, 0, 0, 0, accel, 3);
}

static void hold(uint16_t pos, uint32_t ms)
{
	down(pos);
	wait(ms);
	up(pos);
	wait(100);
}

TRACE(mouse_keys, cfg_outputs)
{
	tap(0, 30);
	note("two buttons, and a drag");
	down(0);
	wait(20);
	tap(1, 20);
	hold(2, 43);
	up(0);
	wait(100);
	note("one tick, a ramp, a diagonal");
	hold(2, 3);
	hold(2, 203);
	down(2);
	wait(53);
	down(3);
	wait(50);
	up(2);
	wait(50);
	up(3);
	wait(100);
	note("the wheel, both ways");
	hold(4, 103);
	hold(5, 103);
	note("typing while the pointer moves");
	down(2);
	wait(23);
	tap(7, 20);
	up(2);
	wait(50);
	note("the layer goes while a button is down");
	down(6);
	wait(20);
	down(0);
	wait(20);
	up(6);
	wait(20);
	up(0);
}

TRACE(media_keys, cfg_outputs)
{
	tap(8, 30);
	tap(10, 30);
	hold(8, 500);
	note("the last one down owns the report");
	down(8);
	wait(20);
	down(9);
	wait(20);
	up(8);
	wait(20);
	up(9);
	wait(20);
	down(8);
	wait(20);
	down(9);
	wait(20);
	up(9);
	wait(20);
	up(8);
	wait(20);
	note("with a key held");
	down(7);
	wait(20);
	tap(8, 20);
	up(7);
	wait(20);
	note("system control");
	tap(11, 30);
	down(11);
	wait(20);
	tap(12, 20);
	up(11);
}

/* A pointing device on this keyboard: nothing uses its motion today. */
TRACE(motion_without_a_pointer, cfg_plain)
{
	motion(5, -3);
	wait(20);
	down(0);
	wait(20);
	for (int i = 0; i < 10; i++) {
		motion(1, 1);
		wait(1);
	}
	up(0);
}

/* The host is gone while a key goes up, so the release is owed. */
TRACE(host_away, cfg_plain)
{
	coarse_time(100, "the retry is found by the loop's 50 ms poll");
	down(0);
	wait(150);
	host_ready(false);
	up(0);
	wait(300);
	host_ready(true);
	wait(1500);
	note("a whole tap is lost, not sent late");
	host_ready(false);
	tap(1, 50);
	wait(300);
	host_ready(true);
	wait(1500);
	note("a key still held shows up when it is back");
	host_ready(false);
	down(2);
	wait(300);
	host_ready(true);
	wait(1500);
	up(2);
}

/* ---- encoders and the slider ---------------------------------------------------------- */

static void cfg_encoders(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[1] = {.type = REMAPPR_BH_MOMENTARY, .hold = 2},
				[2] = {.type = REMAPPR_BH_LAYER_TAP,
				       .tap = USAGE('c'),
				       .hold = 1,
				       .flavor = REMAPPR_TH_TAP_PREFERRED},
				[3] = KEY(LSHIFT),
				[4] = {.type = REMAPPR_BH_STICKY_MOD, .hold = REMAPPR_MOD_LCTRL},
			},
		[1] = {[16] = KEY(ENTER)},
	};
	static const struct cell extra[] = {
		{.type = REMAPPR_BH_CONSUMER, .tap = 0xE9},
		{.type = REMAPPR_BH_CONSUMER, .tap = 0xEA},
		KEY(0x4F),
		KEY(0x50),
		{.type = REMAPPR_BH_KEY_MODS, .tap = 0x2B, .hold = REMAPPR_MOD_LALT},
		{.type = REMAPPR_BH_MACRO, .tap = 0},
		{.type = REMAPPR_BH_TO, .hold = 2},
		{.type = REMAPPR_BH_TO, .hold = 0},
	};

	put_keymap(b, cells, extra, ARRAY_SIZE(extra));
	put_light(b, 0U);
	bb_macros_begin(b, 1);
	bb_macro_begin(b, 2);
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('x'));
	bb_macro_step(b, REMAPPR_MACRO_TAP, USAGE('y'));
	bb_macros_end(b);
	bb_encoders_begin(b, 4);
	bb_encoder(b, 0, ANY_LAYER, EXTRA(0), EXTRA(1), EXTRA(4));
	bb_encoder(b, 0, 1, EXTRA(2), EXTRA(3), UNBOUND);
	bb_encoder(b, 1, 0, EXTRA(4), EXTRA(5), UNBOUND);
	bb_encoder(b, 1, 2, EXTRA(6), EXTRA(7), UNBOUND);
	bb_encoders_end(b);
}

TRACE(encoders, cfg_encoders)
{
	show_view();
	turn(0, 1);
	wait(20);
	turn(0, -1);
	wait(20);
	note("three detents in one event");
	turn(0, 3);
	wait(20);
	turn(0, 0);
	wait(20);
	note("the push is a key, on two layers");
	tap(16, 20);
	down(0);
	wait(20);
	tap(16, 20);
	turn(0, 1);
	wait(20);
	turn(0, -2);
	wait(20);
	note("encoder 1 has nothing on layer 1");
	turn(1, 1);
	wait(20);
	up(0);
	wait(20);
	note("layer 2 falls back to every layer for encoder 0");
	down(1);
	wait(20);
	turn(0, 1);
	wait(20);
	up(1);
	wait(20);
	note("a chord and a macro");
	turn(1, 1);
	wait(20);
	turn(1, -1);
	wait(200);
	note("with Shift held, and a sticky Ctrl");
	down(3);
	wait(20);
	turn(1, 1);
	wait(20);
	up(3);
	wait(20);
	tap(4, 20);
	turn(1, 1);
	wait(20);
	tap(8, 20);
	note("a layer key and a turn in one instant");
	down(0);
	turn(0, 1);
	up(0);
	turn(0, 1);
	wait(20);
	note("a turn while a layer-tap is undecided");
	down(2);
	wait(50);
	turn(0, 1);
	wait(20);
	up(2);
	wait(20);
	note("more detents than the queue holds, with a release behind them");
	down(8);
	wait(20);
	turn(0, 40);
	up(8);
	wait(50);
	note("the encoder that switches the base layer");
	down(1);
	wait(20);
	turn(1, 1);
	wait(20);
	up(1);
	wait(20);
	turn(1, -1);
	wait(20);
	turn(1, 1);
}

static void cfg_sliders(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[1] = {.type = REMAPPR_BH_MOMENTARY, .hold = 2},
			},
	};
	static const struct cell extra[] = {
		{.type = REMAPPR_BH_CONSUMER, .tap = 0xE9},
		{.type = REMAPPR_BH_CONSUMER, .tap = 0xEA},
	};
	/* slider, layer, kind, arg, min, max */
	static const uint8_t steps[] = {0, 0, REMAPPR_SLIDER_KIND_STEPS, 10, 0, 0};
	static const uint8_t light[] = {
		0, 1, REMAPPR_SLIDER_KIND_LEVEL, REMAPPR_SLIDER_TARGET_RGB_BRIGHTNESS, 0, 200};

	put_keymap(b, cells, extra, ARRAY_SIZE(extra));
	put_light(b, 0U);
	bb_sliders_begin(b, 2);
	bb_slider(b, steps, EXTRA(0), EXTRA(1));
	bb_slider(b, light, UNBOUND, UNBOUND);
	bb_sliders_end(b);
}

/* The slider's own driver reads it every 10 ms and filters what it reads; both
 * start at power-on, so the times are fixed. */
TRACE(sliders, cfg_sliders)
{
	wait(5); /* between two reads */
	slide(12);
	wait(100);
	slide(45);
	wait(100);
	slide(46);
	wait(100);
	slide(0);
	wait(100);
	note("the brightness, on layer 1");
	down(0);
	wait(20);
	slide(50);
	wait(100);
	slide(100);
	wait(100);
	up(0);
	wait(20);
	note("back on layer 0, from where it is now");
	slide(80);
	wait(100);
	note("layer 2 has no slider");
	down(1);
	wait(20);
	slide(20);
	wait(100);
	up(1);
	wait(20);
	note("a layer key and a move in one instant");
	down(0);
	slide(60);
	wait(100);
	up(0);
}

/* ---- lights, output, system ------------------------------------------------------------- */

#define LIGHT(what) {.type = REMAPPR_BH_LIGHTING, .tap = what, .hold = REMAPPR_LIGHT_UNDERGLOW}
#define OUTPUT(what, profile) {.type = REMAPPR_BH_OUTPUT, .tap = what, .hold = profile}
#define SYSTEM(what)          {.type = REMAPPR_BH_SYSTEM, .tap = what}

static void cfg_device(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = LIGHT(REMAPPR_LIGHT_TOGGLE),
				[1] = LIGHT(REMAPPR_LIGHT_BRI_UP),
				[2] = LIGHT(REMAPPR_LIGHT_HUE_UP),
				[3] = LIGHT(REMAPPR_LIGHT_SAT_DOWN),
				[4] = OUTPUT(REMAPPR_OUT_BLE, 2),
				[5] = OUTPUT(REMAPPR_OUT_BT_NEXT, REMAPPR_OUTPUT_NO_PROFILE),
				[6] = OUTPUT(REMAPPR_OUT_BT_PREV, REMAPPR_OUTPUT_NO_PROFILE),
				[7] = OUTPUT(REMAPPR_OUT_BT_CLEAR, REMAPPR_OUTPUT_NO_PROFILE),
				[8] = OUTPUT(REMAPPR_OUT_USB, REMAPPR_OUTPUT_NO_PROFILE),
				[9] = SYSTEM(REMAPPR_SYS_NKRO_TOGGLE),
				[10] = SYSTEM(REMAPPR_SYS_EXT_POWER_TOGGLE),
				[11] = SYSTEM(REMAPPR_SYS_EXT_POWER_ON),
				[12] = {.type = REMAPPR_BH_PERIPHERAL,
					.tap = REMAPPR_PERIPH_HAPTIC,
					.hold = REMAPPR_HAPTIC_CLICK},
				[13] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
				[14] = {.type = REMAPPR_BH_TAP_DANCE,
					.term = 150,
					.sub = 0,
					.subs = 2},
				[15] = SYSTEM(REMAPPR_SYS_RESET),
			},
	};
	static const struct cell subs[] = {LIGHT(REMAPPR_LIGHT_OFF),
					   OUTPUT(REMAPPR_OUT_BT_NEXT, REMAPPR_OUTPUT_NO_PROFILE)};

	PUT(b, cells);
	put_subs(b, subs, ARRAY_SIZE(subs));
}

TRACE(device_actions, cfg_device)
{
	note("lights");
	tap(0, 50);
	tap(0, 50);
	tap(1, 50);
	tap(2, 50);
	tap(3, 50);
	note("held, it still acts once");
	hold(2, 500);
	note("the BLE host; the USB key does nothing");
	tap(4, 20);
	tap(5, 20);
	tap(6, 20);
	tap(7, 20);
	tap(8, 20);
	note("rollover mode, the switched rail, the motor");
	tap(9, 20);
	tap(9, 20);
	show_rail();
	tap(10, 20);
	show_rail();
	tap(11, 20);
	show_rail();
	tap(12, 20);
	wait(200);
	note("behind a tap-dance");
	tap(14, 20);
	wait(200);
	tap(14, 20);
	tap(14, 20);
	wait(200);
	note("reset, on the press");
	down(15);
}

/* Per-key colors: key n is LED n, red on layer 0 and green on layer 1. */
static void cfg_key_colors(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] = {[0] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
		       [1] = {.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 1}},
	};
	static uint8_t colors[2U * KEYS * 3U];

	for (uint16_t i = 0U; i < 2U * KEYS; i++) {
		colors[i * 3U + i / KEYS] = 40U + 10U * (i % KEYS);
	}
	put_keymap(b, cells, NULL, 0U);
	bb_rgb(b, 2, KEYS, true, colors);
}

TRACE(key_colors, cfg_key_colors)
{
	hold(0, 100);
	tap(1, 50);
	tap(8, 50);
	tap(1, 50);
	note("a layer that comes and goes in one instant");
	down(0);
	up(0);
	wait(100);
	note("the app's base layer");
	set_layer(1);
	wait(100);
	set_layer(0);
}

/* ---- a config push -------------------------------------------------------------------- */

/* Every key types something else than on cfg_outputs and cfg_plain. */
static void cfg_other(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] = {[0] = KEY(0x1E),
		       [1] = KEY(0x1F),
		       [2] = KEY(0x20),
		       [3] = KEY(0x21),
		       [8] = KEY(0x22),
		       [16] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1}},
		[1] = {[0] = KEY(0x23)},
	};

	put_keymap(b, cells, NULL, 0U);
	put_light(b, 85U);
}

/* The label of a mouse, and only tables this keyboard applies. */
static void cfg_mouse_label(struct bb *b)
{
	bb_personality(b, REMAPPR_PERSONALITY_MOUSE_NODE);
	cfg_other(b);
}

TRACE(config_labelled_mouse, cfg_mouse_label)
{
	show_leds();
	tap(0, 30);
	down(16);
	wait(20);
	tap(0, 30);
	up(16);
	wait(50);
}

/* A combo on a behavior that is not there. */
static void cfg_broken(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS];
	static const uint16_t two[] = {0, 1};

	PUT(b, cells);
	bb_combos_begin(b, 1);
	bb_combo(b, two, 2, 50, ANY_LAYER, EXTRA(50));
	bb_combos_end(b);
}

static void push_held(void)
{
	boot();
	push(cfg_plain);
	show_leds();
	note("a key and a modifier held across a push, and up after it");
	down(0);
	down(12);
	wait(50);
	push(cfg_other);
	up(0);
	wait(50);
	up(12);
	wait(50);
	tap(0, 20);
	note("held across a refused push");
	down(1);
	wait(50);
	push(cfg_broken);
	up(1);
	wait(50);
	tap(1, 20);
	note("a layer key held across a push");
	down(16);
	wait(20);
	tap(0, 20);
	push(cfg_outputs);
	tap(7, 20);
	up(16);
	wait(20);
	note("a mouse button, a mouse move and a media key held");
	down(0);
	down(2);
	down(8);
	wait(53);
	push(cfg_other);
	up(0);
	up(2);
	up(8);
	wait(50);
	tap(0, 20);
}

TRACE_PARTS(push_while_held, push_held)

static void push_deciding(void)
{
	boot();
	push(cfg_tap_hold);
	note("a tap-hold key held as a modifier");
	down(0);
	wait(250);
	push(cfg_other);
	up(0);
	wait(50);
	push(cfg_macros);
	note("a macro that waits for its key");
	down(2);
	wait(300);
	push(cfg_other);
	up(2);
	wait(50);
	tap(2, 20);
	note("an app base layer does not outlive a push");
	set_layer(1);
	tap(0, 20);
	push(cfg_other);
	tap(0, 20);
}

TRACE_PARTS(push_while_busy, push_deciding)

/* ---- power-on --------------------------------------------------------------------------- */

static void type_built_in(void)
{
	tap(0, 20);
	tap(16, 20);
	tap(4, 20);
	down(4);
	wait(250);
	tap(1, 20);
	up(4);
	wait(20);
	down(3);
	wait(20);
	tap(0, 20);
	wait(100);
	tap(1, 20);
	wait(200);
	tap(1, 20);
	tap(1, 20);
	wait(200);
	tap(2, 20);
	up(3);
	wait(20);
	turn(0, 1);
	slide(50);
	wait(100);
}

static void first_boot(void)
{
	boot();
	type_built_in();
}

static void boot_again(void)
{
	boot();
	note("the built-in keymap is in the store now");
	type_built_in();
}

static void boot_safe(void)
{
	boot_recovery();
	type_built_in();
}

TRACE_PARTS(built_in_keymap, first_boot, boot_again, boot_safe)

static void cfg_kept(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[0] = {.type = REMAPPR_BH_TO_SAVED, .hold = 1},
				[1] = {.type = REMAPPR_BH_TO, .hold = 2},
				[2] = {.type = REMAPPR_BH_UNICODE, .tap = 0x20AC},
				[3] = SYSTEM(REMAPPR_SYS_CLEAR_STORAGE),
				[4] = SYSTEM(REMAPPR_SYS_RESET),
				[5] = {.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 2},
				[6] = SYSTEM(REMAPPR_SYS_FACTORY_RESET),
			},
		[1] =
			{
				[0] = {.type = REMAPPR_BH_TO_SAVED, .hold = 0},
				[1] = {.type = REMAPPR_BH_TO, .hold = 2},
				[2] = {.type = REMAPPR_BH_UNICODE, .tap = 0x20AC},
				[3] = SYSTEM(REMAPPR_SYS_CLEAR_STORAGE),
				[5] = {.type = REMAPPR_BH_TOGGLE_LAYER, .hold = 2},
				[6] = SYSTEM(REMAPPR_SYS_FACTORY_RESET),
				[8] = KEY(0x1E),
			},
		[2] = {[4] = SYSTEM(REMAPPR_SYS_RESET), [8] = KEY(0x1F)},
	};

	PUT(b, cells);
}

static void kept_set(void)
{
	boot();
	push(cfg_kept);
	show_leds();
	tap(8, 20);
	note("the character, before a unicode mode is set and after");
	tap(2, 20);
	set_unicode(REMAPPR_UNICODE_LINUX);
	tap(2, 20);
	wait(400);
	note("a kept base layer: 1, 0 and 1 again; then a layer that is not kept");
	for (int i = 0; i < 3; i++) {
		tap(0, 20);
		tap(8, 20);
	}
	tap(5, 20);
	tap(8, 20);
	note("the power goes with keys held");
	down(9);
	wait(20);
}

static void kept_after_boot(void)
{
	boot();
	show_leds();
	tap(8, 20);
	tap(9, 20);
	tap(2, 20);
	wait(400);
	note("a base layer set without keeping it: a push brings the kept one back");
	tap(1, 20);
	tap(8, 20);
	push(cfg_kept);
	tap(8, 20);
	note("and so does a reset, here by key");
	tap(1, 20);
	tap(8, 20);
	tap(4, 20);
}

static void kept_after_reset(void)
{
	boot();
	tap(8, 20);
	note("clear the config, by key; it still runs until the next power-on");
	tap(3, 20);
	tap(8, 20);
}

static void kept_after_clear(void)
{
	boot();
	note("the built-in keymap, on its own base layer: the kept one went with the config");
	tap(8, 20);
	tap(0, 20);
	push(cfg_kept);
	tap(8, 20);
	note("keep a base layer again, then factory reset, by key");
	tap(0, 20);
	tap(6, 20);
}

static void kept_after_factory(void)
{
	boot();
	tap(8, 20);
	push(cfg_kept);
	tap(8, 20);
	tap(2, 20);
	wait(400);
}

TRACE_PARTS(restart, kept_set, kept_after_boot, kept_after_reset, kept_after_clear,
	    kept_after_factory)

/* ---- direct actions ------------------------------------------------------------------------ */

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)

/* Keys 0 to 4 have a direct action besides what the keymap gives them. */
static void cfg_direct(struct bb *b)
{
	static const struct cell cells[LAYERS][KEYS] = {
		[0] =
			{
				[1] = MOD_TAP('b', REMAPPR_TH_BALANCED),
				[2] = {.type = REMAPPR_BH_CONSUMER, .tap = 0xEA},
				[4] = BLOCK,
				[8] = {.type = REMAPPR_BH_MOMENTARY, .hold = 1},
			},
		[1] = {[0] = KEY(0x1E)},
	};
	const struct remappr_action direct[] = {
		remappr_action_consumer(0xE9),
		remappr_action_consumer(0xE2),
		remappr_action_consumer(0xE9),
		remappr_action_pointer(REMAPPR_MOUSE_KEY, REMAPPR_MBTN_LEFT, 0),
		remappr_action_system(REMAPPR_SYS_NKRO_TOGGLE),
	};

	PUT(b, cells);
	bb_actions_begin(b, ARRAY_SIZE(direct), KEYS);
	for (uint16_t i = 0U; i < ARRAY_SIZE(direct); i++) {
		bb_action(b, i, direct[i].kind, direct[i].code, direct[i].arg0, direct[i].arg1);
	}
	bb_actions_end(b);
}

/* Ruled 2026-12-22: the direct action replaces the keymap binding. */
TRACE(direct_and_keymap, cfg_direct)
{
	show_view();
	tap(0, 30);
	note("on layer 1");
	down(8);
	wait(20);
	tap(0, 30);
	up(8);
	wait(20);
	note("a tap-hold: tap, hold");
	tap(1, 30);
	wait(300);
	hold(1, 300);
	note("a media key on both");
	tap(2, 30);
	note("a mouse button and a letter");
	tap(3, 30);
	note("a system action on a blocked key");
	tap(4, 30);
}

/* A combo of keys 2 and 3, and a direct action on @p key. */
static void put_combo_and_direct(struct bb *b, uint16_t key)
{
	static const struct cell cells[LAYERS][KEYS];
	static const struct cell out = KEY(ENTER);
	static const uint16_t two[] = {2, 3};

	put_keymap(b, cells, &out, 1U);
	put_light(b, 0U);
	bb_combos_begin(b, 1);
	bb_combo(b, two, 2, 50, ANY_LAYER, EXTRA(0));
	bb_combos_end(b);
	bb_actions_begin(b, 1, KEYS);
	bb_action(b, key, REMAPPR_ACT_CONSUMER, 0xE9, 0, 0);
	bb_actions_end(b);
}

static void cfg_combo_on_direct(struct bb *b)
{
	put_combo_and_direct(b, 3U);
}

static void cfg_combo_beside_direct(struct bb *b)
{
	put_combo_and_direct(b, 4U);
}

static void chord(void)
{
	down(2);
	wait(10);
	down(3);
	wait(80);
	up(2);
	up(3);
	wait(20);
}

/* Ruled 2026-12-28: a push may not put a combo on a key with a direct action, which
 * the engine never sees; a config from before that rule still runs. */
static void combo_and_direct_parts(void)
{
	store(cfg_combo_on_direct);
	boot();
	note("in flash from before: the key runs its direct action, the combo never forms");
	chord();
	note("the same config, pushed");
	push(cfg_combo_on_direct);
	chord();
	note("the direct action on a key beside the combo");
	push(cfg_combo_beside_direct);
	chord();
	tap(4, 30);
}

TRACE_PARTS(combo_and_direct, combo_and_direct_parts)

#endif
