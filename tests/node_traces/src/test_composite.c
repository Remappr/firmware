/*
 * The input scripts of a keyboard with a trackball (composite.overlay, README.md):
 * one node, one config, one pointer report. Golden files: golden/composite/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/action.h>
#include <remappr/behavior_table.h>
#include <remappr/config_blob.h>
#include <remappr/mouse.h>
#include <remappr/rgb.h>

#include "trace.h"

/* The node's positions: 16 matrix keys, the encoder's push, the eight buttons of a
 * mouse, the extra key. */
enum {
	K_CLICK = 1, /* &mouse left */
	K_LAYER = 2, /* layer 1 while held */
	K_MOVE = 3,  /* moves the pointer right while held */
	LEFT = 17,
	RIGHT = 18,
	BACK = 20,
	SIDE_KEY = 25,
	KEYS = 26,
	LAYERS = 2,
};

enum {
	B_PASS,
	B_CLICK,
	B_LAYER,
	B_MOVE,
	B_ONE,
	B_X,
	B_LETTER, /* and one for each position after it */
};

#define USAGE(c) (0x04U + (c) - 'a')

/* Half the sensor's resolution, the wheel upside down, and the back button reports
 * as forward. */
static void put_pointer(struct bb *b)
{
	static const uint8_t map[8] = {0, 1, 2, 4, 3, 5, 6, 7};

	bb_mouse_v2(b, 800, REMAPPR_MOUSE_FLAG_INVERT_WHEEL, NULL, 0, 1, map);
}

/* Letters on layer 0, but for the keys above; the trackball's buttons pass, except
 * the back button, which types 1. On layer 1 the right button types x. */
static void put_keymap(struct bb *b, uint16_t keys)
{
	static const uint8_t light[] = {
		1, REMAPPR_LIGHT_UNDERGLOW, REMAPPR_RGB_SOLID, 0, 255, 128, 0};
	uint16_t idx[LAYERS * KEYS] = {0};

	/* One steady color, so that the LEDs say nothing. */
	bb_table_begin(b, REMAPPR_TBL_LIGHTING, 1);
	for (size_t i = 0U; i < sizeof(light); i++) {
		bb_put8(b, light[i]);
	}
	bb_table_end(b);

	bb_layer(b, LAYERS, keys, 200, 0);
	(void)bb_behaviors_begin(b, B_LETTER + SIDE_KEY + 1);
	bb_behavior(b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOUSE, 0, 0, REMAPPR_MOUSE_KEY, REMAPPR_MBTN_LEFT, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOMENTARY, 0, 0, 0, 1, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_MOUSE, 0, 0, REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, 0x1E, 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, USAGE('x'), 0, 0, 0, 0);
	for (uint16_t i = 0U; i <= SIDE_KEY; i++) {
		bb_behavior(b, REMAPPR_BH_KEY, 0, 0, USAGE('a') + i, 0, 0, 0, 0);
	}
	bb_behaviors_end(b);
	for (uint16_t i = 0U; i < keys; i++) {
		idx[i] = (i >= LEFT && i < SIDE_KEY) ? B_PASS : B_LETTER + i;
	}
	idx[K_CLICK] = B_CLICK;
	idx[K_LAYER] = B_LAYER;
	idx[K_MOVE] = B_MOVE;
	if (keys == KEYS) {
		idx[BACK] = B_ONE;
		idx[keys + RIGHT] = B_X;
	}
	bb_bindings(b, idx, LAYERS * keys);
}

static void cfg_ball(struct bb *b)
{
	put_pointer(b);
	put_keymap(b, KEYS);
}

static void drag(void)
{
	for (int i = 0; i < 3; i++) {
		motion(10, -4);
		wait(5);
	}
}

/* Types, points and clicks at once: every source goes into one report, and a release
 * clears only its own hold. */
TRACE(typing_and_pointing, cfg_ball)
{
	show_node();
	tap(0, 30);
	tap(SIDE_KEY, 30);
	motion(10, -4);
	wait(20);
	note("an unbound button is a mouse button, a bound one is a key");
	tap(LEFT, 30);
	tap(BACK, 30);
	note("on the other layer the right button is a key too");
	tap(RIGHT, 30);
	down(K_LAYER);
	wait(20);
	tap(RIGHT, 30);
	up(K_LAYER);
	wait(20);
	note("a key holds the mouse button while the ball moves");
	down(K_CLICK);
	wait(20);
	drag();
	note("typing does not end the drag");
	tap(0, 30);
	note("the ball's own button goes down and up under it");
	tap(LEFT, 30);
	drag();
	up(K_CLICK);
	wait(20);
	note("the other way round");
	down(LEFT);
	wait(20);
	tap(K_CLICK, 30);
	drag();
	up(LEFT);
	wait(20);
	note("a mouse key moves the pointer under the ball");
	down(K_MOVE);
	wait(52);
	motion(0, 20);
	wait(50);
	up(K_MOVE);
	wait(20);
	note("an encoder no binding takes is a wheel");
	turn(0, 2);
	wait(20);
}

/* A keymap for the keys alone, as the keyboard had before it got a ball. */
static void cfg_keys_only(struct bb *b)
{
	put_pointer(b);
	put_keymap(b, LEFT);
}

TRACE(keymap_of_the_keys_alone, cfg_keys_only)
{
	tap(0, 30);
	tap(LEFT, 30);
	tap(BACK, 30);
	down(K_CLICK);
	drag();
	up(K_CLICK);
	wait(20);
}

/* The rule of every position: its direct action, then the keymap, then the button. */
static void cfg_direct(struct bb *b)
{
	put_pointer(b);
	put_keymap(b, KEYS);
	bb_actions_begin(b, 5, KEYS);
	bb_action(b, 0, REMAPPR_ACT_POINTER, REMAPPR_MOUSE_KEY, REMAPPR_MBTN_RIGHT, 0);
	bb_action(b, 5, REMAPPR_ACT_DEVICE, REMAPPR_DEV_DPI_SET, 3200, 0);
	bb_action(b, 6, REMAPPR_ACT_DEVICE, REMAPPR_DEV_SNIPER, 400, 0);
	bb_action(b, LEFT, REMAPPR_ACT_CONSUMER, 0xE9, 0, 0);
	bb_action(b, BACK, REMAPPR_ACT_POINTER, REMAPPR_MOUSE_KEY, REMAPPR_MBTN_MIDDLE, 0);
	bb_actions_end(b);
}

TRACE(direct_action_first, cfg_direct)
{
	tap(0, 30);
	tap(LEFT, 30);
	tap(BACK, 30);
	tap(RIGHT, 30);
	note("a key sets the ball's resolution");
	motion(16, 16);
	wait(20);
	tap(5, 30);
	motion(16, 16);
	wait(20);
	down(6);
	wait(20);
	motion(16, 16);
	wait(20);
	up(6);
	wait(20);
	motion(16, 16);
	wait(20);
}

/* A combo of key 0 and the ball's left button, a direct action on another one. */
static void put_combo_and_direct(struct bb *b, uint16_t button)
{
	static const uint16_t two[] = {0, LEFT};

	put_pointer(b);
	put_keymap(b, KEYS);
	bb_combos_begin(b, 1);
	bb_combo(b, two, 2, 50, 0xFF, B_ONE);
	bb_combos_end(b);
	bb_actions_begin(b, 1, KEYS);
	bb_action(b, button, REMAPPR_ACT_CONSUMER, 0xE9, 0, 0);
	bb_actions_end(b);
}

static void cfg_combo_on_direct(struct bb *b)
{
	put_combo_and_direct(b, LEFT);
}

static void cfg_combo_beside_direct(struct bb *b)
{
	put_combo_and_direct(b, RIGHT);
}

/* The ball's buttons are positions like the keys: no combo on one with a direct
 * action. */
static void ball_combo_parts(void)
{
	boot();
	push(cfg_combo_on_direct);
	push(cfg_combo_beside_direct);
	down(0);
	wait(10);
	down(LEFT);
	wait(80);
	up(0);
	up(LEFT);
	wait(20);
	tap(RIGHT, 30);
}

TRACE_PARTS(combo_and_direct, ball_combo_parts)

/* A cluster member's mouse shares the report too, and a config does not end its hold. */
static void ball_and_member(void)
{
	boot_with_members(1);
	push(cfg_ball);
	member_button(0, true);
	wait(20);
	tap(LEFT, 30);
	tap(K_CLICK, 30);
	motion(10, -4);
	member_motion(3, 3);
	wait(20);
	down(LEFT);
	wait(20);
	member_button(0, false);
	wait(20);
	up(LEFT);
	wait(20);
	member_button(1, true);
	wait(20);
	down(LEFT);
	wait(20);
	push(cfg_ball);
	member_button(1, false);
	wait(20);
	up(LEFT);
	wait(20);
}

TRACE_PARTS(ball_with_a_member, ball_and_member)

/* The coordinator loses its role: the member's buttons go up, the node's own stay. */
static void ball_loses_the_role(void)
{
	boot_with_members(1);
	member_button(0, true);
	member_button(1, true);
	down(RIGHT);
	wait(20);
	rival_coordinator(true);
	motion(10, -4);
	wait(20);
	up(RIGHT);
	wait(20);
	rival_coordinator(false);
	member_button(0, true);
	member_motion(3, 3);
	wait(20);
	member_button(0, false);
	wait(20);
}

TRACE_PARTS(ball_and_role_changes, ball_loses_the_role)

/* Reports go out at the set rate, whoever moves the pointer. */
TRACE(paced_reports, cfg_ball)
{
	set_rate(125);
	for (int i = 0; i < 40; i++) {
		motion(2, 2);
		if (i == 10) {
			down(K_CLICK);
		} else if (i == 30) {
			up(K_CLICK);
		}
		wait(1);
	}
	wait(20);
	set_rate(8000);
}

static void cfg_bad_dpi(struct bb *b)
{
	static const uint8_t map[8] = {0, 1, 2, 3, 4, 5, 6, 7};

	bb_mouse_v2(b, 6400, 0, NULL, 0, 1, map);
	put_keymap(b, KEYS);
}

static void cfg_bad_action(struct bb *b)
{
	put_keymap(b, KEYS);
	bb_actions_begin(b, 1, KEYS);
	bb_action(b, 7, REMAPPR_ACT_DEVICE, REMAPPR_DEV_SNIPER, 6400, 0);
	bb_actions_end(b);
}

static void cfg_no_keymap(struct bb *b)
{
	put_pointer(b);
}

/* No config, then one that both functions read, then what they refuse. */
static void ball_first_boot(void)
{
	boot();
	note("the built-in keymap: the ball's buttons are mouse buttons");
	tap(0, 30);
	tap(LEFT, 30);
	tap(BACK, 30);
	motion(10, -4);
	wait(20);
	note("a button held over a push lets go");
	down(LEFT);
	wait(20);
	push(cfg_ball);
	motion(10, -4);
	wait(20);
	up(LEFT);
	wait(20);
	tap(LEFT, 30);
	tap(BACK, 30);
	note("a resolution the sensor lacks, in either table, and no keymap");
	push(cfg_bad_dpi);
	push(cfg_bad_action);
	push(cfg_no_keymap);
	tap(BACK, 30);
	motion(10, -4);
	wait(20);
}

static void ball_after_restart(void)
{
	boot();
	tap(0, 30);
	tap(BACK, 30);
	tap(LEFT, 30);
	motion(10, -4);
	wait(20);
}

static void ball_recovery(void)
{
	boot_recovery();
	show_node();
	motion(10, -4);
	wait(20);
	tap(LEFT, 30);
}

TRACE_PARTS(ball_restart, ball_first_boot, ball_after_restart, ball_recovery)
