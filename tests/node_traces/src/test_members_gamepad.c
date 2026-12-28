/*
 * The input scripts of a coordinator that has the gamepad interface but no gamepad
 * controls (cluster.overlay, README.md): a keyboard that shows its host the gamepads of
 * its two members. Golden files: golden/members_gamepad/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "trace.h"

#define KEY  0
#define REST 8U /* the hat */

static void both_play(void)
{
	boot_with_members(2);
	member_pad(0, 1, REST, 500, 0);
	wait(30);
	tap(KEY, 30);
	member_pad(1, 3, 2, 0, 9000);
	wait(30);
	member_pad(0, 0, REST, 0, 0);
	wait(30);
	member_pad(1, 0, REST, 0, 0);
	wait(300);
	note("a stick has the axis until another one moves");
	member_pad(0, 0, REST, 20000, 0);
	wait(300);
	member_pad(1, 0, REST, -20000, 0);
	wait(300);
	note("letting the first one go changes nothing");
	member_pad(0, 0, REST, 0, 0);
	wait(300);
	member_pad(1, 0, REST, 0, 0);
	wait(300);
}

TRACE_PARTS(members_play, both_play)

/* The last one to leave leaves the gamepad at rest. */
static void both_leave(void)
{
	boot_with_members(2);
	member_pad(0, 1, 0, 20000, 0);
	wait(300);
	member_pad(1, 2, REST, 0, -9000);
	wait(300);
	member_unplug(0);
	wait(300);
	member_silent(1);
	wait(600);
}

TRACE_PARTS(members_leave_holding, both_leave)

/* It never had a gamepad of its own to report: only what is held comes back. */
static void host_goes(void)
{
	boot_with_members(1);
	coarse_time(1000, "the node looks for the host now and then");
	host_ready(false);
	wait(1000);
	host_ready(true);
	wait(1000);
	member_pad(0, 1, REST, 5000, 0);
	wait(1000);
	host_ready(false);
	wait(2000);
	host_ready(true);
	wait(2000);
	member_pad(0, 0, REST, 0, 0);
	wait(1000);
}

TRACE_PARTS(host_away_under_a_member, host_goes)
