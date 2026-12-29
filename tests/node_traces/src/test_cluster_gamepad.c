/*
 * The input scripts of a coordinator with a gamepad of its own and two members that have
 * one too (gamepad.overlay, cluster.overlay, README.md): one gamepad for the host. Golden
 * files: golden/cluster_gamepad/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_table.h>

#include "trace.h"

/* The node's own (test_gamepad.c): the built-in keymap leaves them native. */
enum {
	KEY = 0,
	PAD_A = 26,
	PAD_UP = 28,
};

#define REST 8U /* the hat */

static void all_play(void)
{
	boot_with_members(2);
	note("each plays alone");
	member_pad(0, 1, REST, 0, 0);
	wait(30);
	member_pad(0, 0, REST, 0, 0);
	wait(30);
	member_pad(1, 0, 2, 500, 0);
	wait(30);
	member_pad(1, 0, REST, 0, 0);
	wait(30);
	tap(PAD_A, 30);
	note("all hold one button, and the hat's directions add up");
	member_pad(0, 1, REST, 0, 0);
	wait(10);
	down(PAD_A);
	wait(10);
	member_pad(1, 1, 2, 0, 0);
	wait(10);
	down(PAD_UP);
	wait(10);
	member_pad(0, 0, REST, 0, 0);
	wait(10);
	up(PAD_A);
	wait(10);
	member_pad(1, 0, REST, 0, 0);
	wait(10);
	up(PAD_UP);
	wait(300);
	note("a stick has the axis until another one moves");
	member_pad(0, 0, REST, 20000, 0);
	wait(300);
	stick(0, 50);
	wait(300);
	member_pad(1, 0, REST, 600, 0);
	wait(300);
	member_pad(1, 0, REST, 9000, 0);
	wait(300);
	note("back at the centre it gives the axis to one that is over");
	member_pad(1, 0, REST, 0, 0);
	wait(300);
	member_pad(0, 0, REST, 0, 0);
	wait(300);
	stick(50, 50);
	wait(300);
	note("typing goes on");
	member_pad(0, 2, REST, 7000, 0);
	wait(10);
	tap(KEY, 30);
	member_pad(0, 0, REST, 0, 0);
	wait(300);
}

TRACE_PARTS(members_play, all_play)

/* A member that goes lets go of what it held, and only of that. */
static void leave_holding(void)
{
	boot_with_members(2);
	member_pad(0, 3, 0, 20000, -300);
	wait(300);
	member_pad(1, 1, REST, 0, 9000);
	wait(300);
	member_unplug(0);
	wait(300);
	note("and comes back with it still held");
	member_join(0);
	member_pad(0, 3, 0, 20000, -300);
	wait(300);
	member_silent(1);
	wait(600);
	member_silent(0);
	wait(600);
}

TRACE_PARTS(members_leave_holding, leave_holding)

/* Another node leads for a while: only the node's own state stays. */
static void lose_the_lead(void)
{
	boot_with_members(2);
	down(PAD_A);
	stick(100, 50);
	wait(300);
	member_pad(0, 2, REST, 0, 0);
	wait(100);
	rival_coordinator(true);
	wait(300);
	up(PAD_A);
	wait(100);
	rival_coordinator(false);
	member_pad(0, 0, REST, 0, 0);
	wait(100);
	member_pad(0, 2, REST, 0, 0);
	wait(100);
	member_pad(0, 0, REST, 0, 0);
	stick(50, 50);
	wait(300);
}

TRACE_PARTS(another_coordinator, lose_the_lead)

/* The host goes and comes back under a held button, and once it is let go meanwhile. */
static void host_goes(void)
{
	boot_with_members(1);
	coarse_time(1000, "the node looks for the host now and then");
	member_pad(0, 1, REST, 5000, 0);
	wait(500);
	host_ready(false);
	wait(2000);
	host_ready(true);
	wait(2000);
	host_ready(false);
	wait(1000);
	member_pad(0, 0, REST, 0, 0);
	wait(1000);
	host_ready(true);
	wait(3000);
}

TRACE_PARTS(host_away_under_a_member, host_goes)

/* A new config lets go of the node's own buttons, not of a member's. */
static void cfg_plain(struct bb *b)
{
	static const uint16_t idx[32];

	bb_layer(b, 1, ARRAY_SIZE(idx), 200, 0);
	(void)bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, idx, ARRAY_SIZE(idx));
}

static void push_while_all_hold(void)
{
	boot_with_members(1);
	down(PAD_A);
	wait(20);
	member_pad(0, 2, REST, 5000, 0);
	wait(100);
	push(cfg_plain);
	wait(300);
	up(PAD_A);
	wait(100);
	member_pad(0, 0, REST, 0, 0);
	wait(300);
}

TRACE_PARTS(push_while_held, push_while_all_hold)
