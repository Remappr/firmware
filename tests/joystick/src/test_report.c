/*
 * Joystick report unit tests (docs/plans/input-layout-joystick-plan.md §4): the
 * 17-byte HID encoding, counted holds, the hat from held cardinals and the
 * default action of an unbound button. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the pure joystick lib, no abstraction

#include <string.h>

#include <remappr/joystick.h>
#include <zephyr/ztest.h>

/* Buttons 1 and 3, hat right, X full right, Y full up, Rx 0x1234, Ry -1. */
static const uint8_t golden[REMAPPR_JOY_REPORT_LEN] = {
	0x05, 0x00, 0x00, 0x00, /* buttons            */
	0x02,                   /* hat = 2 (right)    */
	0xFF, 0x7F,             /* X  =  32767        */
	0x01, 0x80,             /* Y  = -32767        */
	0x00, 0x00,             /* Z                  */
	0x34, 0x12,             /* Rx =  0x1234       */
	0xFF, 0xFF,             /* Ry = -1            */
	0x00, 0x00,             /* Rz                 */
};

ZTEST(joystick_report, test_encode_golden)
{
	struct remappr_joy_report r = {
		.buttons = 0x5U,
		.hat = 2U,
		.axis = {32767, -32767, 0, 0x1234, -1, 0},
	};
	uint8_t out[REMAPPR_JOY_REPORT_LEN];

	remappr_joy_report_encode(&r, out);
	zassert_mem_equal(out, golden, sizeof(golden));
}

ZTEST(joystick_report, test_reset_is_centred_and_empty)
{
	struct remappr_joy_state st;
	struct remappr_joy_report r;

	remappr_joy_reset(&st, 0U);
	zassert_equal(st.hat_ways, REMAPPR_JOY_HAT_8WAY, "unset = 8-way");
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.buttons, 0U);
	zassert_equal(r.hat, REMAPPR_JOY_HAT_CENTRED);
	for (int i = 0; i < REMAPPR_GAMEPAD_AXES; i++) {
		zassert_equal(r.axis[i], 0);
	}
}

ZTEST(joystick_report, test_button_holds_count)
{
	struct remappr_joy_state st;
	struct remappr_joy_report r;

	remappr_joy_reset(&st, 8U);
	remappr_joy_button(&st, 0, true);
	remappr_joy_button(&st, 0, true); /* a second input on button 1 */
	remappr_joy_button(&st, 31, true);
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.buttons, 0x80000001U);

	remappr_joy_button(&st, 0, false);
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.buttons & 1U, 1U, "still held by the other input");
	remappr_joy_button(&st, 0, false);
	remappr_joy_button(&st, 0, false); /* a stray release stays at zero */
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.buttons, 0x80000000U);

	remappr_joy_button(&st, 32, true); /* past the report: ignored */
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.buttons, 0x80000000U);
}

ZTEST(joystick_report, test_hat_8way_and_cancel)
{
	uint8_t held[4] = {0};

	zassert_equal(remappr_joy_hat(held, 8U), REMAPPR_JOY_HAT_CENTRED);
	held[0] = 1; /* up */
	zassert_equal(remappr_joy_hat(held, 8U), 0U);
	held[1] = 1; /* + right */
	zassert_equal(remappr_joy_hat(held, 8U), 1U);
	held[2] = 1; /* + down: up/down cancel -> right */
	zassert_equal(remappr_joy_hat(held, 8U), 2U);
	held[3] = 1; /* + left: all cancel */
	zassert_equal(remappr_joy_hat(held, 8U), REMAPPR_JOY_HAT_CENTRED);
	memset(held, 0, sizeof(held));
	held[2] = held[3] = 1;
	zassert_equal(remappr_joy_hat(held, 8U), 5U, "down-left");
	held[2] = 0;
	held[0] = 1;
	zassert_equal(remappr_joy_hat(held, 8U), 7U, "up-left");
}

ZTEST(joystick_report, test_hat_4way_keeps_vertical)
{
	uint8_t held[4] = {1, 1, 0, 0}; /* up + right */

	zassert_equal(remappr_joy_hat(held, 4U), 0U);
	held[0] = 0;
	held[2] = 1; /* right + down */
	zassert_equal(remappr_joy_hat(held, 4U), 4U);
	held[2] = 0;
	zassert_equal(remappr_joy_hat(held, 4U), 2U, "a cardinal stays");
}

ZTEST(joystick_report, test_hat_dir_holds_its_cardinals)
{
	struct remappr_joy_state st;
	struct remappr_joy_report r;

	remappr_joy_reset(&st, 8U);
	remappr_joy_hat_dir(&st, 3, true); /* down-right action */
	remappr_joy_hat_dir(&st, 2, true); /* the d-pad right */
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.hat, 3U);
	remappr_joy_hat_dir(&st, 3, false);
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.hat, 2U, "right still held by the d-pad");
	remappr_joy_hat_dir(&st, 8, true); /* not a direction */
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.hat, 2U);
}

ZTEST(joystick_report, test_axis_hold_overrides_analog)
{
	struct remappr_joy_state st;
	struct remappr_joy_report r;

	remappr_joy_reset(&st, 8U);
	remappr_joy_set_axis(&st, 2, 1000);
	remappr_joy_axis_hold(&st, 2, 32767, true);
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.axis[2], 32767);
	remappr_joy_axis_hold(&st, 2, 32767, false);
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.axis[2], 1000, "back to the analog value");
}

ZTEST(joystick_report, test_release_all_keeps_analog)
{
	struct remappr_joy_state st;
	struct remappr_joy_report r;

	remappr_joy_reset(&st, 4U);
	remappr_joy_set_axis(&st, 0, -500);
	remappr_joy_button(&st, 4, true);
	remappr_joy_hat_dir(&st, 0, true);
	remappr_joy_axis_hold(&st, 1, 100, true);
	remappr_joy_release_all(&st);
	remappr_joy_snapshot(&st, &r);
	zassert_equal(r.buttons, 0U);
	zassert_equal(r.hat, REMAPPR_JOY_HAT_CENTRED);
	zassert_equal(r.axis[0], -500);
	zassert_equal(r.axis[1], 0);
	zassert_equal(st.hat_ways, 4U, "hat ways kept");
}

ZTEST(joystick_report, test_default_actions)
{
	struct remappr_action a = remappr_joy_default_action(0, -1);

	zassert_equal(a.kind, REMAPPR_ACT_GAMEPAD_BUTTON);
	zassert_equal(a.code, 1U, "position 0 is button 1");
	a = remappr_joy_default_action(31, -1);
	zassert_equal(a.code, 32U);
	a = remappr_joy_default_action(32, -1);
	zassert_equal(a.kind, REMAPPR_ACT_NONE, "past the 32nd button");
	a = remappr_joy_default_action(5, 6);
	zassert_equal(a.kind, REMAPPR_ACT_GAMEPAD_HAT);
	zassert_equal(a.code, 6U, "a d-pad direction moves the hat");
}

ZTEST_SUITE(joystick_report, NULL, NULL, NULL, NULL, NULL);
