/*
 * The input scripts of a keyboard with a trackball and gamepad controls (gamepad.overlay,
 * README.md): three functions, one node, one config. Golden files: golden/gamepad/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/action.h>
#include <remappr/behavior_table.h>
#include <remappr/config_blob.h>
#include <remappr/mouse.h>
#include <remappr/rgb.h>

#include "trace.h"

/* The node's positions: 16 matrix keys, the encoder's push, a mouse's eight buttons, the
 * extra key, then the gamepad's buttons. */
enum {
	K_A = 1,    /* direct action: gamepad button 1 */
	K_HAT = 2,  /* direct action: hat right */
	K_AXIS = 3, /* direct action: axis Z held at half */
	LEFT = 17,
	SIDE_KEY = 25,
	PAD_A = 26,
	PAD_B = 27,
	PAD_UP = 28,
	PAD_RIGHT = 31,
	KEYS = 32,
};

#define USAGE(c) (0x04U + (c) - 'a')

/* The stick's inputs swapped onto X and Y. */
static void put_joystick(struct bb *b, uint16_t version)
{
	bb_table_begin(b, REMAPPR_TBL_JOYSTICK, version);
	bb_put8(b, 8); /* hat ways */
	bb_put8(b, 2);
	for (uint8_t i = 0U; i < 2U; i++) {
		bb_put8(b, i);
		bb_put8(b, 1U - i);
		for (int k = 0; version == 1U && k < 6; k++) {
			bb_put8(b, 0);
		}
	}
	bb_table_end(b);
}

/* Letters on the keys, the pointer's and the gamepad's buttons native, but for B: it
 * types x. */
static void put_keymap(struct bb *b)
{
	static const uint8_t light[] = {
		1, REMAPPR_LIGHT_UNDERGLOW, REMAPPR_RGB_SOLID, 0, 255, 128, 0};
	uint16_t idx[KEYS] = {0};

	bb_table_begin(b, REMAPPR_TBL_LIGHTING, 1);
	for (size_t i = 0U; i < sizeof(light); i++) {
		bb_put8(b, light[i]);
	}
	bb_table_end(b);

	bb_layer(b, 1, KEYS, 200, 0);
	(void)bb_behaviors_begin(b, 1 + LEFT + 2);
	bb_behavior(b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	for (uint16_t i = 0U; i < LEFT; i++) {
		bb_behavior(b, REMAPPR_BH_KEY, 0, 0, USAGE('a') + i, 0, 0, 0, 0);
		idx[i] = 1U + i;
	}
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, USAGE('z'), 0, 0, 0, 0);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, USAGE('x'), 0, 0, 0, 0);
	bb_behaviors_end(b);
	idx[SIDE_KEY] = 1U + LEFT;
	idx[PAD_B] = 2U + LEFT;
	bb_bindings(b, idx, KEYS);

	bb_actions_begin(b, 3, KEYS);
	bb_action(b, K_A, REMAPPR_ACT_GAMEPAD_BUTTON, 1, 0, 0);
	bb_action(b, K_HAT, REMAPPR_ACT_GAMEPAD_HAT, 2, 0, 0);
	bb_action(b, K_AXIS, REMAPPR_ACT_GAMEPAD_AXIS, 2, 16384, 0);
	bb_actions_end(b);
}

static void cfg_pad(struct bb *b)
{
	put_joystick(b, 2);
	put_keymap(b);
}

/* Types, points and plays at once: three reports, and none disturbs another. */
TRACE(three_functions, cfg_pad)
{
	show_node();
	tap(0, 30);
	tap(SIDE_KEY, 30);
	motion(10, -4);
	wait(20);
	tap(LEFT, 30);
	note("a gamepad button is one, a bound one is a key");
	tap(PAD_A, 30);
	tap(PAD_B, 30);
	note("two directions of the d-pad are a diagonal");
	down(PAD_UP);
	wait(20);
	tap(PAD_RIGHT, 30);
	up(PAD_UP);
	wait(20);
	note("the stick, its inputs swapped");
	stick(100, 50);
	wait(50);
	note("typing, a click and motion with the stick held");
	tap(0, 30);
	tap(LEFT, 30);
	motion(10, -4);
	wait(20);
	stick(50, 0);
	wait(50);
	stick(50, 50);
	wait(50);
}

/* Any key may be a gamepad control, and shares it with the real one. */
TRACE(keys_as_a_gamepad, cfg_pad)
{
	tap(K_A, 30);
	tap(K_HAT, 30);
	tap(K_AXIS, 30);
	note("the last holder lets go");
	down(PAD_A);
	wait(20);
	tap(K_A, 30);
	up(PAD_A);
	wait(20);
	note("typing goes on under a held one");
	down(K_A);
	wait(20);
	tap(0, 30);
	up(K_A);
	wait(20);
}

static void cfg_old_table(struct bb *b)
{
	put_joystick(b, 1);
	put_keymap(b);
}

/* No config, then one all three read, then a table a composite refuses. */
static void pad_first_boot(void)
{
	boot();
	note("the built-in keymap: the gamepad's buttons are its own");
	tap(0, 30);
	tap(PAD_A, 30);
	tap(PAD_B, 30);
	stick(100, 50);
	wait(50);
	note("a button held over a push lets go, the stick stays");
	down(PAD_A);
	wait(20);
	push(cfg_pad);
	up(PAD_A);
	wait(20);
	tap(PAD_B, 30);
	push(cfg_old_table);
	tap(PAD_B, 30);
}

static void pad_after_restart(void)
{
	boot();
	tap(PAD_A, 30);
	tap(PAD_B, 30);
	tap(K_A, 30);
}

static void pad_recovery(void)
{
	boot_recovery();
	show_node();
	tap(PAD_A, 30);
}

TRACE_PARTS(pad_restart, pad_first_boot, pad_after_restart, pad_recovery)

/* A host that stops reading gets the last state when it is back. */
TRACE(host_away, cfg_pad)
{
	coarse_time(100, "the retry is a poll");
	host_ready(false);
	down(PAD_A);
	wait(100);
	host_ready(true);
	wait(200);
	up(PAD_A);
	wait(100);
}
