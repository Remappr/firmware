/*
 * Remappr pointer accumulator (architecture plan §15/§29, M9). See
 * lib/mouse/include/remappr/mouse.h. Pure C: deltas sum in a wide intermediate and
 * saturate to the §15 wire ranges (int16 motion, int8 wheel) only at snapshot,
 * matching the device link core's saturating accumulation (lib/radio_link).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/mouse.h>

static int16_t sat16(int32_t v)
{
	return (int16_t)((v > INT16_MAX) ? INT16_MAX
					 : (v < INT16_MIN) ? INT16_MIN : v);
}

static int8_t sat8(int32_t v)
{
	return (int8_t)((v > INT8_MAX) ? INT8_MAX
				       : (v < INT8_MIN) ? INT8_MIN : v);
}

/* Saturating i32 accumulate: deltas pile up for as long as no snapshot drains
 * them (a stalled link), and signed overflow would be undefined behavior. The
 * wire ranges are int16/int8 anyway, so clamping at the i32 rails loses nothing. */
static int32_t sat_add32(int32_t acc, int32_t d)
{
	if (d > 0 && acc > INT32_MAX - d) {
		return INT32_MAX;
	}
	if (d < 0 && acc < INT32_MIN - d) {
		return INT32_MIN;
	}
	return acc + d;
}

void remappr_mouse_reset(struct remappr_mouse_acc *acc)
{
	if (acc == NULL) {
		return;
	}
	acc->dx = 0;
	acc->dy = 0;
	acc->wheel = 0;
	acc->hwheel = 0;
	acc->buttons = 0;
	acc->dirty = false;
}

void remappr_mouse_move(struct remappr_mouse_acc *acc, int32_t dx, int32_t dy)
{
	if (acc == NULL) {
		return;
	}
	acc->dx = sat_add32(acc->dx, dx);
	acc->dy = sat_add32(acc->dy, dy);
	if (dx != 0 || dy != 0) {
		acc->dirty = true;
	}
}

void remappr_mouse_wheel(struct remappr_mouse_acc *acc, int32_t wheel,
			 int32_t hwheel)
{
	if (acc == NULL) {
		return;
	}
	acc->wheel = sat_add32(acc->wheel, wheel);
	acc->hwheel = sat_add32(acc->hwheel, hwheel);
	if (wheel != 0 || hwheel != 0) {
		acc->dirty = true;
	}
}

void remappr_mouse_button(struct remappr_mouse_acc *acc, uint8_t button,
			  bool pressed)
{
	uint8_t bit;
	uint8_t next;

	if (acc == NULL || button > REMAPPR_MOUSE_BUTTON_MAX) {
		return;
	}
	bit = (uint8_t)(1U << button);
	next = pressed ? (uint8_t)(acc->buttons | bit)
		       : (uint8_t)(acc->buttons & (uint8_t)~bit);
	if (next != acc->buttons) {
		acc->buttons = next;
		acc->dirty = true;
	}
}

void remappr_mouse_set_buttons(struct remappr_mouse_acc *acc, uint8_t buttons)
{
	if (acc == NULL) {
		return;
	}
	if (buttons != acc->buttons) {
		acc->buttons = buttons;
		acc->dirty = true;
	}
}

bool remappr_mouse_pending(const struct remappr_mouse_acc *acc)
{
	return acc != NULL && acc->dirty;
}

bool remappr_mouse_snapshot(struct remappr_mouse_acc *acc,
			    struct remappr_radio_mouse *out)
{
	if (acc == NULL || out == NULL || !acc->dirty) {
		return false;
	}
	out->buttons = acc->buttons;
	out->dx = sat16(acc->dx);
	out->dy = sat16(acc->dy);
	out->wheel = sat8(acc->wheel);
	out->hwheel = sat8(acc->hwheel);

	/* Deltas are relative — consume what this report carries and keep the
	 * rest for the next one (a fast flick past the report range is delayed,
	 * not cut off); buttons latch until released. */
	acc->dx -= out->dx;
	acc->dy -= out->dy;
	acc->wheel -= out->wheel;
	acc->hwheel -= out->hwheel;
	acc->dirty = acc->dx != 0 || acc->dy != 0 || acc->wheel != 0 || acc->hwheel != 0;
	return true;
}
