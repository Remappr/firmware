/*
 * The input scripts of a coordinator whose members send their own positions: the
 * keyboard of app.overlay with two members on its node bus (cluster.overlay), its
 * keymap covering the whole cluster (README.md). Golden files:
 * golden/cluster_positions/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_table.h>
#include <remappr/cluster_id.h>
#include <remappr/config_blob.h>
#include <remappr/rgb.h>

#include "trace.h"

enum {
	OWN = 17,      /* the node's own positions; 2 encoders and a slider beside them */
	LAYERS = 2,
	K_LAYER = 3,   /* layer 1 while held */
	K_COMBO = 5,   /* with P_COMBO: Enter */
	P_TAP = 18,    /* s tapped, shift held (200 ms) */
	P_MEDIA = 19,  /* volume up on layer 1 */
	P_COMBO = 20,
	ENTER = 0x28,
	SHIFT = 0xE1,
	SIDE_L = REMAPPR_SIDE_LEFT,
	SIDE_R = REMAPPR_SIDE_RIGHT,
	SIDE_X = REMAPPR_SIDE_NONE,
};

/* The behaviors before the one of each position. */
enum { B_PASS, B_LAYER, B_TAP, B_MEDIA, B_ENTER, B_FIRST };

/* Every position types the usage of its number on layer 0: a at 0, r at 17, z at 25,
 * 1 at 26. Encoder e turns through the usages from 40 + 2 e, slider s through those
 * from 50 + 2 s. */
static void put_keymap(struct bb *b, uint16_t positions)
{
	static const uint8_t light[] = {
		1, REMAPPR_LIGHT_UNDERGLOW, REMAPPR_RGB_SOLID, 0, 255, 128, 0};
	const uint16_t combo[] = {K_COMBO, P_COMBO};
	uint16_t idx[LAYERS * 64];

	bb_table_begin(b, REMAPPR_TBL_LIGHTING, 1); /* one steady color: it says nothing */
	for (size_t i = 0U; i < sizeof(light); i++) {
		bb_put8(b, light[i]);
	}
	bb_table_end(b);

	bb_layer(b, LAYERS, positions, 200, 0);
	(void)bb_behaviors_begin(b, B_FIRST + 64);
	bb_behavior(b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOMENTARY, 0, 0, 0, 1, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOD_TAP, REMAPPR_TH_TAP_PREFERRED, 0, 0x04 + P_TAP,
		    REMAPPR_MOD_LSHIFT, 200, 0, 0);
	bb_behavior(b, REMAPPR_BH_CONSUMER, 0, 0, 0xE9, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, ENTER, 0, 0, 0, 0);
	for (uint16_t i = 0U; i < 64U; i++) {
		bb_behavior(b, REMAPPR_BH_KEY, 0, 0, 0x04 + i, 0, 0, 0, 0);
	}
	bb_behaviors_end(b);

	for (uint16_t i = 0U; i < positions; i++) {
		idx[i] = (i == K_LAYER) ? B_LAYER : (i == P_TAP) ? B_TAP : B_FIRST + i;
		idx[positions + i] = (i == P_MEDIA) ? B_MEDIA : B_PASS;
	}
	bb_bindings(b, idx, LAYERS * positions);

	bb_encoders_begin(b, 5);
	for (uint8_t e = 0U; e < 5U; e++) {
		bb_encoder(b, e, 0, B_FIRST + 40U + 2U * e, B_FIRST + 41U + 2U * e, 0xFFFF);
	}
	bb_encoders_end(b);
	bb_sliders_begin(b, 4);
	for (uint8_t s = 0U; s < 4U; s++) {
		const uint8_t steps[6] = {s, 0, REMAPPR_SLIDER_KIND_STEPS, 2, 0, 0};

		bb_slider(b, steps, B_FIRST + 50U + 2U * s, B_FIRST + 51U + 2U * s);
	}
	bb_sliders_end(b);
	if (positions > P_COMBO) {
		bb_combos_begin(b, 1);
		bb_combo(b, combo, ARRAY_SIZE(combo), 40, 0, B_ENTER);
		bb_combos_end(b);
	}
}

/* No map: the members take the positions above the node's own, or their side's. */
static void cfg_open(struct bb *b)
{
	put_keymap(b, 42);
}

static void press(unsigned int member, uint16_t pos)
{
	member_position(member, pos, true);
	wait(60);
	member_position(member, pos, false);
	wait(20);
}

/* A member's keys are keys of the one keymap: layers, holds and combos of both. */
TRACE(keys, cfg_open)
{
	member_has(0, (struct member_inputs){2, 4, 0, 0, SIDE_X});
	member_join(0);
	show_places();
	press(0, 0);
	show_places();
	press(0, 7);
	note("the node's layer key, a member's key");
	down(K_LAYER);
	wait(20);
	press(0, P_MEDIA - OWN);
	press(0, 0);
	up(K_LAYER);
	wait(20);
	note("the member's shift, the node's key");
	member_position(0, P_TAP - OWN, true);
	wait(250);
	tap(0, 20);
	member_position(0, P_TAP - OWN, false);
	wait(20);
	press(0, P_TAP - OWN);
	note("a combo of both");
	down(K_COMBO);
	wait(10);
	member_position(0, P_COMBO - OWN, true);
	wait(30);
	up(K_COMBO);
	member_position(0, P_COMBO - OWN, false);
	wait(60);
	note("a key is timed from its press, not from its arrival");
	member_late(0, P_TAP - OWN, true, 150);
	wait(100);
	member_position(0, P_TAP - OWN, false);
	wait(20);
	note("it has no such key");
	press(0, 8);
	show_places();
}

static void put_direct(struct bb *b, uint16_t pos)
{
	put_keymap(b, 42);
	bb_actions_begin(b, 1, 42);
	bb_action(b, pos, REMAPPR_ACT_CONSUMER, 0xE9, 0, 0);
	bb_actions_end(b);
}

static void cfg_combo_on_direct(struct bb *b)
{
	put_direct(b, P_COMBO);
}

static void cfg_combo_beside_direct(struct bb *b)
{
	put_direct(b, P_COMBO + 1U);
}

/* A direct action on a member's key: the keymap's combo may not name it. */
static void combo_and_direct_parts(void)
{
	boot();
	member_has(0, (struct member_inputs){2, 5, 0, 0, SIDE_X});
	member_join(0);
	push(cfg_combo_on_direct);
	push(cfg_combo_beside_direct);
	down(K_COMBO);
	wait(10);
	member_position(0, P_COMBO - OWN, true);
	wait(30);
	up(K_COMBO);
	member_position(0, P_COMBO - OWN, false);
	wait(60);
	press(0, P_COMBO + 1U - OWN);
}

TRACE_PARTS(combo_and_direct, combo_and_direct_parts)

/* Encoders and sliders are numbered on from the node's own too. */
TRACE(encoders_and_sliders, cfg_open)
{
	member_has(0, (struct member_inputs){1, 4, 1, 1, SIDE_X});
	member_has(1, (struct member_inputs){1, 4, 2, 2, SIDE_X});
	member_join(0);
	member_join(1);
	press(0, 0);
	press(1, 0);
	turn(1, 1);
	wait(20);
	member_turns(0, 0, true);
	wait(20);
	member_turns(1, 0, false);
	wait(20);
	member_turns(1, 1, true);
	wait(20);
	member_slides(0, 0, 10);
	wait(20);
	member_slides(0, 0, 200);
	wait(20);
	member_slides(1, 0, 200);
	wait(20);
	member_slides(1, 0, 10);
	wait(20);
	member_slides(1, 1, 10);
	wait(20);
	member_slides(1, 1, 200);
	wait(20);
	note("they have no such encoder and slider");
	member_turns(0, 1, true);
	member_slides(0, 1, 10);
	wait(20);
	show_places();
}

/* The halves of a split have fixed places, whichever leads. */
TRACE(right_half_leads, cfg_open)
{
	set_side(SIDE_R);
	tap(0, 20);
	turn(0, 1);
	wait(20);
	member_has(0, (struct member_inputs){1, OWN, 2, 1, SIDE_L});
	member_has(1, (struct member_inputs){1, 4, 1, 1, SIDE_X});
	member_join(0);
	member_join(1);
	press(1, 0);
	press(0, 0);
	press(0, 16);
	member_turns(0, 1, true);
	wait(20);
	member_turns(1, 0, true);
	wait(20);
	show_places();
}

TRACE(left_half_leads, cfg_open)
{
	set_side(SIDE_L);
	tap(0, 20);
	member_has(0, (struct member_inputs){1, OWN, 2, 1, SIDE_R});
	member_join(0);
	press(0, 0);
	member_turns(0, 0, true);
	wait(20);
	member_slides(0, 0, 10);
	wait(20);
	member_slides(0, 0, 200);
	wait(20);
	note("one more right half: above both");
	member_has(1, (struct member_inputs){1, 4, 0, 0, SIDE_R});
	member_join(1);
	press(1, 0);
	show_places();
	member_unplug(1);
	wait(200);
	note("one more left half");
	member_has(1, (struct member_inputs){1, 4, 1, 1, SIDE_L});
	member_join(1);
	press(1, 0);
	member_turns(1, 0, true);
	wait(20);
	show_places();
}

static void cfg_wide(struct bb *b)
{
	put_keymap(b, 56);
}

/* More than its side has room for. */
TRACE(half_too_big, cfg_wide)
{
	set_side(SIDE_L);
	member_has(0, (struct member_inputs){1, 4, 3, 2, SIDE_R});
	member_join(0);
	press(0, 0);
	member_turns(0, 0, true);
	wait(20);
	show_places();
	member_unplug(0);
	wait(200);
	member_has(0, (struct member_inputs){1, OWN + 1, 0, 0, SIDE_R});
	member_has(1, (struct member_inputs){1, 4, 0, 0, SIDE_R});
	member_join(0);
	member_join(1);
	press(0, 0);
	press(1, 0);
	show_places();
}

static const uint8_t uid_0[8] = {0xDE, 0xAD, 0xBE, 0};
static const uint8_t uid_1[8] = {0xDE, 0xAD, 0xBE, 1};

static void put_map(struct bb *b, uint16_t base, uint8_t cols)
{
	const struct bb_cluster_node nodes[] = {
		{uid_0, 8, base, 1, cols, 3, 0},
		{uid_1, 8, 30, 1, 4, 2, 0},
	};

	put_keymap(b, 42);
	bb_cluster(b, 0, nodes, ARRAY_SIZE(nodes));
}

static void cfg_map(struct bb *b)
{
	put_map(b, 20, 4);
}

/* The config names the members: their places outlive them. */
TRACE(places_from_the_config, cfg_map)
{
	member_has(0, (struct member_inputs){1, 4, 1, 1, SIDE_X});
	member_has(1, (struct member_inputs){1, 4, 0, 1, SIDE_X});
	member_join(1);
	press(1, 0);
	member_slides(1, 0, 10);
	member_slides(1, 0, 200);
	wait(20);
	member_join(0);
	press(0, 0);
	member_unplug(1);
	wait(200);
	press(0, 3);
	member_join(1);
	press(1, 3);
	show_places();
}

/* A member that goes lets go of its keys and gives its place back. */
TRACE(places_come_back, cfg_open)
{
	const struct member_inputs has = {1, 4, 1, 1, SIDE_X};

	member_has(0, has);
	member_has(1, has);
	member_join(0);
	member_join(1);
	press(0, 0);
	press(1, 0);
	member_position(0, 1, true);
	member_position(1, 1, true);
	wait(300);
	member_unplug(0);
	wait(200);
	show_places();
	member_position(1, 1, false);
	wait(20);
	member_unplug(1);
	wait(200);
	note("the first to press takes the first place");
	member_join(0);
	member_join(1);
	press(1, 0);
	press(0, 0);
	show_places();
	note("gone without a word");
	member_position(0, 0, true);
	member_silent(0);
	wait(600);
	show_places();
	note("more plugs than there are places");
	for (int i = 0; i < 18; i++) {
		member_join(0);
		press(0, 0);
		member_unplug(0);
		wait(200);
	}
	show_places();
}

static void cfg_own(struct bb *b)
{
	put_keymap(b, OWN);
}

static void cfg_overlap(struct bb *b)
{
	put_map(b, 28, 4);
}

static void cfg_outside(struct bb *b)
{
	put_map(b, 40, 4);
}

static void config_changes(void)
{
	boot();
	member_has(0, (struct member_inputs){1, 4, 0, 0, SIDE_X});
	member_join(0);
	note("the built-in keymap has no room for it");
	member_key(0, 0x04, true);
	wait(20);
	member_key(0, 0x04, false);
	wait(20);
	push(cfg_open);
	press(0, 0);
	show_places();
	push(cfg_map);
	press(0, 0);
	show_places();
	note("held through a push");
	member_position(0, 1, true);
	wait(20);
	push(cfg_open);
	member_position(0, 1, false);
	wait(20);
	press(0, 1);
	push(cfg_overlap);
	member_key(0, 0x05, true);
	wait(20);
	member_key(0, 0x05, false);
	wait(20);
	push(cfg_outside);
	push(cfg_own);
	member_key(0, 0x06, true);
	wait(20);
	member_key(0, 0x06, false);
	wait(20);
	show_places();
	push(cfg_open);
	press(0, 0);
}

TRACE_PARTS(configs, config_changes)

/* A member with more keys than there is room: the node takes positions no more. */
TRACE(no_room, cfg_open)
{
	member_has(0, (struct member_inputs){3, 10, 0, 0, SIDE_X});
	member_join(0);
	member_position(0, 0, true);
	wait(200);
	show_places();
}

static void lose_the_role(void)
{
	boot();
	push(cfg_open);
	member_has(0, (struct member_inputs){1, 4, 0, 0, SIDE_X});
	member_join(0);
	member_position(0, 0, true);
	member_position(0, P_TAP - OWN, true);
	wait(300);
	rival_coordinator(true);
	tap(0, 30);
	rival_coordinator(false);
	member_position(0, 0, false);
	member_position(0, P_TAP - OWN, false);
	wait(30);
	press(0, 0);
	show_places();
}

TRACE_PARTS(roles, lose_the_role)

/* A held key survives the coordinator's reset: the member names it again. */
static void before_the_reset(void)
{
	boot();
	push(cfg_open);
	member_has(0, (struct member_inputs){1, 4, 0, 0, SIDE_X});
	member_join(0);
	member_position(0, 0, true);
	wait(30);
}

static void after_the_reset(void)
{
	static const uint8_t held[] = {0, 3};
	static const uint8_t left[] = {3};

	boot();
	member_has(0, (struct member_inputs){1, 4, 0, 0, SIDE_X});
	member_join(0);
	member_lists_held(0, held, ARRAY_SIZE(held));
	wait(30);
	member_lists_held(0, left, ARRAY_SIZE(left));
	wait(30);
	member_position(0, 3, false);
	wait(30);
	show_places();
}

TRACE_PARTS(reset, before_the_reset, after_the_reset)
