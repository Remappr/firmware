/*
 * The input scripts of a keyboard with a trackball and gamepad controls while another
 * node leads its cluster (parent.overlay, README.md): what goes to that coordinator, and
 * what is held when it comes and goes. Golden files: golden/member_gamepad/.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>

#include <remappr/function.h>

#include "parent.h"
#include "trace.h"
#include "trace_internal.h"

/* The node's own (test_gamepad.c): the built-in keymap leaves them native. */
enum {
	KEY = 0,
	PAD_A = 26,
	PAD_B = 27,
};

#define KEYS    REMAPPR_FN_KBD
#define POINTER REMAPPR_NODE_CAP_MOTION
#define REPORTS REMAPPR_NODE_CAP_FN_REPORT

void parent_got_pad(const uint8_t r[REMAPPR_FN_REPORT_GAMEPAD_LEN])
{
	static uint8_t last[REMAPPR_FN_REPORT_GAMEPAD_LEN];

	if (memcmp(last, r, sizeof(last)) == 0) {
		return; /* the bus repeats what is held */
	}
	memcpy(last, r, sizeof(last));
	trace_rec("coordinator: gamepad buttons %x hat %u axes %d %d %d", sys_get_le32(r), r[4],
		  (int16_t)sys_get_le16(&r[5]), (int16_t)sys_get_le16(&r[7]),
		  (int16_t)sys_get_le16(&r[9]));
}

void parent_got_input(const struct remappr_input_event *ev)
{
	trace_rec("coordinator: kind %u input %04x %s", ev->kind, ev->input_id,
		  ev->pressed ? "down" : "up");
}

static void leads(const char *what, uint32_t caps, uint32_t functions)
{
	trace_rec("> another node leads, %s", what);
	parent_greets(caps, functions);
	wait(1000);
}

static void leaves(void)
{
	trace_rec("> it is gone");
	parent_gone();
	wait(3000);
}

/* Its gamepad is the coordinator's while that one leads, with nothing touched. */
static void held_all_along(void)
{
	boot();
	down(PAD_A);
	stick(100, 50);
	wait(300);
	leads("with a pointer and a gamepad", POINTER | REPORTS, KEYS | REMAPPR_FN_GAMEPAD);
	down(PAD_B);
	wait(100);
	motion(5, 0);
	wait(100);
	tap(KEY, 30);
	leaves();
	up(PAD_A);
	up(PAD_B);
	stick(50, 50);
	wait(300);
}

TRACE_PARTS(held_while_another_leads, held_all_along)

/* It types through a coordinator without a gamepad, and its gamepad does nothing, on its
 * own cable either. What is held then counts once the coordinator has one. */
static void no_gamepad_there(void)
{
	boot();
	leads("with neither", 0U, KEYS);
	tap(KEY, 30);
	motion(5, 0);
	down(PAD_A);
	wait(300);
	down(PAD_B);
	stick(100, 50);
	wait(300);
	up(PAD_B);
	wait(300);
	leads("with a gamepad", REPORTS, KEYS | REMAPPR_FN_GAMEPAD);
	motion(5, 0);
	wait(100);
	leads("without it again", 0U, KEYS);
	up(PAD_A);
	wait(300);
	leads("and with it", REPORTS, KEYS | REMAPPR_FN_GAMEPAD);
	stick(50, 50);
	wait(300);
}

TRACE_PARTS(a_coordinator_without_a_gamepad, no_gamepad_there)

/* Let go, or moved, while it leads itself: nothing from before goes to the other one. */
static void changed_while_alone(void)
{
	boot();
	leads("with a gamepad", REPORTS, KEYS | REMAPPR_FN_GAMEPAD);
	down(PAD_A);
	stick(100, 50);
	wait(300);
	leaves();
	up(PAD_A);
	down(PAD_B);
	stick(0, 50);
	wait(300);
	leads("with a gamepad", REPORTS, KEYS | REMAPPR_FN_GAMEPAD);
	up(PAD_B);
	stick(50, 50);
	wait(300);
}

TRACE_PARTS(let_go_while_it_leads, changed_while_alone)
