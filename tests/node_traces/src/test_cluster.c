/*
 * The input scripts of a cluster's coordinator: the keyboard of app.overlay with two
 * members on its node bus (cluster.overlay, README.md). The members send resolved
 * usages, as every preset does. Golden files: golden/cluster/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_table.h>

#include "trace.h"

/* The built-in keymap: a, b, c at 0 to 2; e, shift while held, at 4. */
enum {
	K_A = 0,
	K_SHIFT = 4,
};

#define A      0x04U
#define B      0x05U
#define C      0x06U
#define CTRL   0xE0U
#define SHIFT  0xE1U
#define VOL_UP 0x0E9U
#define VOL_DN 0x0EAU
#define SLEEP  0x82U

static void button(unsigned int member, uint8_t idx, bool pressed)
{
	member_pointer(member, REMAPPR_MOUSE_KEY, idx, pressed);
}

/* Whoever holds it last keeps it down: keys, modifiers, usages and buttons. */
static void all_type(void)
{
	boot_with_members(2);
	note("each types alone");
	member_key(0, A, true);
	wait(30);
	member_key(0, A, false);
	wait(30);
	member_key(1, B, true);
	wait(30);
	member_key(1, B, false);
	wait(30);
	tap(K_A, 30);
	note("all three hold one key");
	member_key(0, A, true);
	wait(10);
	down(K_A);
	wait(10);
	member_key(1, A, true);
	wait(10);
	member_key(0, A, false);
	wait(10);
	up(K_A);
	wait(10);
	member_key(1, A, false);
	wait(10);
	note("a member's modifier on another's key, and on the node's");
	member_key(0, SHIFT, true);
	wait(10);
	member_key(1, SHIFT, true);
	wait(10);
	member_key(1, B, true);
	wait(10);
	tap(K_A, 10);
	member_key(0, SHIFT, false);
	wait(10);
	member_key(1, B, false);
	wait(10);
	member_key(1, SHIFT, false);
	wait(10);
	note("the last media or system key pressed is the one the host has");
	member_media(0, VOL_UP);
	wait(10);
	member_media(1, VOL_DN);
	wait(10);
	member_media(0, 0U);
	wait(10);
	member_media(1, 0U);
	wait(10);
	member_system(0, SLEEP);
	wait(10);
	member_system(1, 0U);
	wait(10);
	member_system(0, 0U);
	wait(10);
}

TRACE_PARTS(members_type, all_type)

static void all_point(void)
{
	boot_with_members(2);
	note("both hold the left button");
	button(0, 0U, true);
	wait(10);
	button(1, 0U, true);
	wait(10);
	button(0, 0U, false);
	wait(10);
	button(1, 1U, true);
	wait(10);
	button(1, 0U, false);
	wait(10);
	button(1, 1U, false);
	wait(30);
	note("a drag: its motion is out before the button goes up");
	member_button(0U, true);
	member_motion(20, -3);
	member_motion(20, -3);
	member_button(0U, false);
	wait(30);
	member_scroll(2, -1);
	wait(30);
	note("a mouse key held on a member repeats here");
	member_pointer(1, REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, true);
	wait(52);
	member_pointer(1, REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, false);
	wait(30);
}

TRACE_PARTS(members_point, all_point)

static void hold_one_of_each(unsigned int member)
{
	member_key(member, A, true);
	member_key(member, CTRL, true);
	member_media(member, VOL_UP);
	member_system(member, SLEEP);
	button(member, 0U, true);
	member_pointer(member, REMAPPR_MOUSE_SCROLL, REMAPPR_MDIR_UP, true);
	wait(1);
}

/* A member that goes lets go of everything it held, and only of that. */
static void leave_holding(void)
{
	boot_with_members(2);
	member_key(1, A, true);
	member_key(1, B, true);
	button(1, 0U, true);
	wait(20);
	hold_one_of_each(0);
	note("its release is the other's hold: a, b and the button stay");
	member_unplug(0);
	wait(200);
	note("back under a new id, it types; then it is gone without a word");
	member_join(0);
	hold_one_of_each(0);
	member_silent(0);
	wait(600);
	member_key(1, A, false);
	member_key(1, B, false);
	button(1, 0U, false);
	wait(30);
	note("more plugs than there are members to remember");
	for (int i = 0; i < 18; i++) {
		member_join(0);
		hold_one_of_each(0);
		member_unplug(0);
		wait(200);
	}
	note("nothing is left behind");
	tap(K_A, 30);
}

TRACE_PARTS(member_leaves_holding, leave_holding)

/* The bus tracks 16 held keys for each member. */
static void hold_many(void)
{
	boot_with_members(1);
	for (uint8_t i = 0U; i < 20U; i++) {
		member_key(0, A + i, true);
		wait(1);
	}
	member_unplug(0);
	wait(200);
	tap(K_A, 30);
}

TRACE_PARTS(member_holds_many, hold_many)

/* Another node becomes the coordinator, then this one again. */
static void lose_the_role(void)
{
	boot_with_members(2);
	hold_one_of_each(0);
	member_key(1, B, true);
	down(K_SHIFT);
	wait(400);
	rival_coordinator(true);
	note("the node's own key is still held");
	tap(K_A, 30);
	up(K_SHIFT);
	wait(30);
	rival_coordinator(false);
	note("what a member held before is let go once more, to no effect");
	member_key(1, B, false);
	member_key(0, A, false);
	button(0, 0U, false);
	wait(30);
	hold_one_of_each(1);
	member_key(1, A, false);
	member_key(1, CTRL, false);
	member_media(1, 0U);
	member_system(1, 0U);
	button(1, 0U, false);
	member_pointer(1, REMAPPR_MOUSE_SCROLL, REMAPPR_MDIR_UP, false);
	wait(30);
}

TRACE_PARTS(role_changes, lose_the_role)

/* A held key survives the coordinator's reset: the member names it again. */
static void before_the_reset(void)
{
	boot_with_members(1);
	member_key(0, A, true);
	member_key(0, SHIFT, true);
	wait(30);
}

static void after_the_reset(void)
{
	static const uint8_t held[] = {A, SHIFT};
	static const uint8_t left[] = {SHIFT, C};

	boot();
	member_join(0);
	member_lists_held(0, held, ARRAY_SIZE(held));
	wait(30);
	note("a lost release and a lost press");
	member_lists_held(0, left, ARRAY_SIZE(left));
	wait(30);
	member_lists_held(0, NULL, 0U);
	wait(30);
}

TRACE_PARTS(coordinator_resets, before_the_reset, after_the_reset)
