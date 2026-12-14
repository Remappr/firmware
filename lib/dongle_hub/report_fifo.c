/*
 * Per-interface HID input-report queue for the dongle's USB side
 * (lib/dongle_hub/include/remappr/dongle_report_fifo.h). Pure logic, unit-tested on
 * native_sim (tests/dongle_hub).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/dongle_report_fifo.h>

#include <errno.h>
#include <string.h>

static uint8_t slot(const struct remappr_rfifo *f, uint8_t nth)
{
	return (uint8_t)((f->head + nth) % REMAPPR_RFIFO_DEPTH);
}

static struct remappr_rfifo_entry *newest(struct remappr_rfifo *f)
{
	return f->count == 0U ? NULL : &f->e[slot(f, f->count - 1U)];
}

/* A slot for one more report: a fresh one, or the newest when full. */
static struct remappr_rfifo_entry *claim(struct remappr_rfifo *f)
{
	if (f->count == REMAPPR_RFIFO_DEPTH) {
		f->collapsed++;
		return newest(f);
	}
	f->count++;
	return newest(f);
}

void remappr_rfifo_clear(struct remappr_rfifo *f)
{
	f->head = 0U;
	f->count = 0U;
}

int remappr_rfifo_push(struct remappr_rfifo *f, const uint8_t *data, size_t len)
{
	if (len == 0U || len > REMAPPR_RFIFO_DATA_MAX) {
		return -EINVAL;
	}

	const struct remappr_rfifo_entry *last = newest(f);

	if (last != NULL && last->len == len && memcmp(last->data, data, len) == 0) {
		return 0; /* the host will already end in this state */
	}

	struct remappr_rfifo_entry *e = claim(f);

	e->len = (uint8_t)len;
	memcpy(e->data, data, len);
	return 0;
}

static int16_t sat_add16(int16_t a, int16_t b)
{
	return (int16_t)CLAMP((int32_t)a + b, INT16_MIN, INT16_MAX);
}

static int8_t sat_add8(int8_t a, int8_t b)
{
	return (int8_t)CLAMP((int32_t)a + b, INT8_MIN, INT8_MAX);
}

/* Fold the newest entry's motion into @p m (buttons: @p m wins). */
static void fold_motion(const struct remappr_rfifo_entry *e, struct remappr_radio_mouse *m)
{
	struct remappr_radio_mouse prev;

	(void)remappr_radio_mouse_decode(e->data, &prev);
	m->dx = sat_add16(prev.dx, m->dx);
	m->dy = sat_add16(prev.dy, m->dy);
	m->wheel = sat_add8(prev.wheel, m->wheel);
	m->hwheel = sat_add8(prev.hwheel, m->hwheel);
}

int remappr_rfifo_push_mouse(struct remappr_rfifo *f, const struct remappr_radio_mouse *m)
{
	struct remappr_radio_mouse acc = *m;
	struct remappr_rfifo_entry *last = newest(f);
	const bool same_buttons = last != NULL && last->data[0] == m->buttons;
	const bool full = f->count == REMAPPR_RFIFO_DEPTH;
	struct remappr_rfifo_entry *e;

	if (same_buttons || full) {
		/* Pure motion merges for free; a button change only merges (and
		 * counts a collapse) once there is no slot left. */
		f->collapsed += same_buttons ? 0U : 1U;
		fold_motion(last, &acc);
		e = last;
	} else {
		f->count++;
		e = newest(f);
	}

	if (remappr_radio_mouse_encode(&acc, e->data) != REMAPPR_RP_OK) {
		return -EINVAL;
	}
	e->len = REMAPPR_RADIO_MOUSE_PAYLOAD;
	return 0;
}

const struct remappr_rfifo_entry *remappr_rfifo_peek(const struct remappr_rfifo *f)
{
	return f->count == 0U ? NULL : &f->e[f->head];
}

void remappr_rfifo_pop(struct remappr_rfifo *f)
{
	if (f->count == 0U) {
		return;
	}
	f->head = slot(f, 1U);
	f->count--;
}
