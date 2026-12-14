/*
 * Remappr pointer motion transform (device-config plan, step 3). See
 * lib/mouse/include/remappr/mouse.h. Pure C, integer only: each axis keeps the remainder
 * of its last division, so motion slower than one output count still adds up
 * and nothing drifts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/mouse.h>

#include <string.h>

void remappr_mouse_motion_defaults(struct remappr_mouse_motion *m)
{
	memset(m, 0, sizeof(*m));
	for (uint8_t i = 0; i < REMAPPR_MOUSE_BUTTONS; i++) {
		m->button_map[i] = i;
	}
}

void remappr_mouse_xform_reset(struct remappr_mouse_xform *x)
{
	memset(x, 0, sizeof(*x));
}

uint16_t remappr_mouse_accel_mult(const struct remappr_mouse_accel_point *pts,
				  uint8_t count, uint32_t speed)
{
	uint16_t mult = 100U;

	if (pts == NULL) {
		return mult;
	}
	for (uint8_t i = 0; i < count; i++) {
		if (speed >= pts[i].speed_in) {
			mult = pts[i].mult_x100;
		}
	}
	return mult;
}

static uint32_t abs32(int32_t v)
{
	return (v < 0) ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
}

/* (v * num + *rem) / den, truncated toward zero; the rest goes back to *rem. */
static int32_t scale_carry(int32_t v, int64_t num, int64_t den, int64_t *rem)
{
	int64_t total = (int64_t)v * num + *rem;
	int64_t out = total / den;

	*rem = total - out * den;
	if (out > INT32_MAX) {
		return INT32_MAX;
	}
	if (out < INT32_MIN) {
		return INT32_MIN;
	}
	return (int32_t)out;
}

void remappr_mouse_xform_move(struct remappr_mouse_xform *x,
			      const struct remappr_mouse_motion *m,
			      int32_t dx, int32_t dy, int32_t out[2])
{
	int32_t a = dx;
	int32_t b = dy;

	if (m->flags & REMAPPR_MOUSE_FLAG_SWAP_XY) {
		a = dy;
		b = dx;
	}
	if (m->flags & REMAPPR_MOUSE_FLAG_INVERT_X) {
		a = -a;
	}
	if (m->flags & REMAPPR_MOUSE_FLAG_INVERT_Y) {
		b = -b;
	}

	/* One factor for both steps: (cpi / native) x (curve / 100). A board that
	 * declares no native resolution is not scaled. */
	uint32_t native = (m->native_cpi != 0U) ? m->native_cpi : 1U;
	uint32_t cpi = (m->native_cpi == 0U) ? 1U
		       : (m->cpi != 0U)      ? m->cpi
					     : m->native_cpi;
	uint32_t speed = (abs32(dx) > abs32(dy)) ? abs32(dx) : abs32(dy);
	int64_t num = (int64_t)cpi *
		      remappr_mouse_accel_mult(m->accel, m->accel_point_count, speed);
	int64_t den = (int64_t)native * 100;

	out[0] = scale_carry(a, num, den, &x->rem_x);
	out[1] = scale_carry(b, num, den, &x->rem_y);
}

/* v / div with the remainder carried, so a high-resolution wheel reports one
 * step per div counts instead of dropping the partial ones. */
static int32_t divide_carry(int32_t v, int32_t div, int32_t *rem)
{
	int64_t total = (int64_t)v + *rem;
	int64_t out = total / div;

	*rem = (int32_t)(total - out * div);
	return (int32_t)out;
}

void remappr_mouse_xform_wheel(struct remappr_mouse_xform *x,
			       const struct remappr_mouse_motion *m,
			       int32_t wheel, int32_t hwheel, int32_t out[2])
{
	int32_t div = (m->scroll_divisor > 1U) ? m->scroll_divisor : 1;
	int32_t w = (m->flags & REMAPPR_MOUSE_FLAG_INVERT_WHEEL) ? -wheel : wheel;
	int32_t h = (m->flags & REMAPPR_MOUSE_FLAG_INVERT_HWHEEL) ? -hwheel : hwheel;

	out[0] = divide_carry(w, div, &x->rem_wheel);
	out[1] = divide_carry(h, div, &x->rem_hwheel);
}

int remappr_mouse_map_button(const struct remappr_mouse_motion *m,
			     uint8_t button)
{
	if (button >= REMAPPR_MOUSE_BUTTONS) {
		return -1;
	}
	uint8_t to = m->button_map[button];

	return (to <= REMAPPR_MOUSE_BUTTON_MAX) ? (int)to : -1;
}
