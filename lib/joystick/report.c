/*
 * Remappr joystick — the report state and its 17-byte HID encoding
 * (docs/plans/input-layout-joystick-plan.md §4): counted button, hat-direction and
 * axis holds, the hat from the held cardinals, and what an unbound button
 * does. Pure C; see lib/joystick/include/remappr/joystick.h.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Dispatch Map (Tier 0) — applied — the held-cardinal mask indexes const hat tables (8-way, 4-way) instead of an if-ladder

#include <string.h>

#include <remappr/byte_order.h>
#include <remappr/joystick.h>

/* Cardinal bits, in dir_held order. */
#define UP    (1U << 0)
#define RIGHT (1U << 1)
#define DOWN  (1U << 2)
#define LEFT  (1U << 3)

#define C REMAPPR_JOY_HAT_CENTRED

/* Hat value of a cardinal mask once opposites have cancelled. */
static const uint8_t hat_8way[16] = {
	[0] = C, [UP] = 0, [UP | RIGHT] = 1, [RIGHT] = 2, [RIGHT | DOWN] = 3,
	[DOWN] = 4, [DOWN | LEFT] = 5, [LEFT] = 6, [LEFT | UP] = 7,
};

/* 4-way: a diagonal reports its vertical direction. */
static const uint8_t hat_4way[16] = {
	[0] = C, [UP] = 0, [UP | RIGHT] = 0, [RIGHT] = 2, [RIGHT | DOWN] = 4,
	[DOWN] = 4, [DOWN | LEFT] = 4, [LEFT] = 6, [LEFT | UP] = 0,
};

/* The cardinals a hat direction holds. */
static const uint8_t dir_cardinals[REMAPPR_GAMEPAD_HAT_DIRS] = {
	UP, UP | RIGHT, RIGHT, RIGHT | DOWN, DOWN, DOWN | LEFT, LEFT, LEFT | UP,
};

void remappr_joy_report_encode(const struct remappr_joy_report *r,
			       uint8_t out[REMAPPR_JOY_REPORT_LEN])
{
	wr_u32(&out[0], r->buttons);
	out[4] = (uint8_t)(r->hat & 0x0FU);
	for (uint8_t i = 0; i < REMAPPR_GAMEPAD_AXES; i++) {
		wr_u16(&out[5U + 2U * i], (uint16_t)r->axis[i]);
	}
}

void remappr_joy_reset(struct remappr_joy_state *st, uint8_t hat_ways)
{
	memset(st, 0, sizeof(*st));
	st->hat_ways = (hat_ways == REMAPPR_JOY_HAT_4WAY) ? REMAPPR_JOY_HAT_4WAY
							   : REMAPPR_JOY_HAT_8WAY;
}

void remappr_joy_release_all(struct remappr_joy_state *st)
{
	memset(st->button_held, 0, sizeof(st->button_held));
	memset(st->dir_held, 0, sizeof(st->dir_held));
	memset(st->axis_held, 0, sizeof(st->axis_held));
}

/* One edge of a hold count: saturating up, never below zero. */
static void count_edge(uint8_t *count, bool pressed)
{
	if (pressed) {
		*count = (*count == UINT8_MAX) ? UINT8_MAX : (uint8_t)(*count + 1U);
		return;
	}
	*count = (*count == 0U) ? 0U : (uint8_t)(*count - 1U);
}

void remappr_joy_button(struct remappr_joy_state *st, uint8_t index, bool pressed)
{
	if (index < REMAPPR_GAMEPAD_BUTTONS) {
		count_edge(&st->button_held[index], pressed);
	}
}

void remappr_joy_hat_dir(struct remappr_joy_state *st, uint8_t dir, bool pressed)
{
	if (dir >= REMAPPR_GAMEPAD_HAT_DIRS) {
		return;
	}
	for (uint8_t i = 0; i < 4U; i++) {
		if (dir_cardinals[dir] & (1U << i)) {
			count_edge(&st->dir_held[i], pressed);
		}
	}
}

void remappr_joy_axis_hold(struct remappr_joy_state *st, uint8_t axis,
			   int16_t value, bool pressed)
{
	if (axis >= REMAPPR_GAMEPAD_AXES) {
		return;
	}
	count_edge(&st->axis_held[axis], pressed);
	if (pressed) {
		st->axis_hold[axis] = value;
	}
}

void remappr_joy_set_axis(struct remappr_joy_state *st, uint8_t axis, int16_t value)
{
	if (axis < REMAPPR_GAMEPAD_AXES) {
		st->axis[axis] = value;
	}
}

uint8_t remappr_joy_hat(const uint8_t held[4], uint8_t hat_ways)
{
	uint8_t mask = 0U;

	for (uint8_t i = 0; i < 4U; i++) {
		mask |= (held[i] != 0U) ? (uint8_t)(1U << i) : 0U;
	}
	/* Opposite directions cancel (both held = neither). */
	if ((mask & (UP | DOWN)) == (UP | DOWN)) {
		mask &= (uint8_t)~(UP | DOWN);
	}
	if ((mask & (LEFT | RIGHT)) == (LEFT | RIGHT)) {
		mask &= (uint8_t)~(LEFT | RIGHT);
	}
	return (hat_ways == REMAPPR_JOY_HAT_4WAY) ? hat_4way[mask] : hat_8way[mask];
}

void remappr_joy_snapshot(const struct remappr_joy_state *st,
			  struct remappr_joy_report *out)
{
	out->buttons = 0U;
	for (uint8_t i = 0; i < REMAPPR_GAMEPAD_BUTTONS; i++) {
		out->buttons |= (st->button_held[i] != 0U) ? (1UL << i) : 0UL;
	}
	out->hat = remappr_joy_hat(st->dir_held, st->hat_ways);
	for (uint8_t i = 0; i < REMAPPR_GAMEPAD_AXES; i++) {
		out->axis[i] = (st->axis_held[i] != 0U) ? st->axis_hold[i] : st->axis[i];
	}
}

struct remappr_action remappr_joy_default_action(uint16_t position, int dpad_dir)
{
	struct remappr_action none = {0};

	if (dpad_dir >= 0 && dpad_dir < (int)REMAPPR_GAMEPAD_HAT_DIRS) {
		return remappr_action_gamepad_hat((uint8_t)dpad_dir);
	}
	if (position >= REMAPPR_GAMEPAD_BUTTONS) {
		return none;
	}
	return remappr_action_gamepad_button((uint8_t)(position + 1U));
}
