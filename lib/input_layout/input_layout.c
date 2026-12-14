/*
 * Remappr input layout — the GET_INPUT_LAYOUT pager and the table source
 * (docs/plans/input-layout-joystick-plan.md §2). Pure C, native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Strategy (Tier 1) — extended — remappr_input_table_ops is one implementation of the ops seam the control core pages through

#include <errno.h>

#include <remappr/byte_order.h>
#include <remappr/input_layout.h>

uint16_t remappr_input_id(uint8_t cls, uint16_t ordinal)
{
	if (ordinal > UINT8_MAX) {
		return REMAPPR_INPUT_ID_NONE;
	}
	return (uint16_t)(((uint16_t)cls << 8) | ordinal);
}

void remappr_input_layout_put_entry(uint8_t *out,
				    const struct remappr_input_entry *e)
{
	out[0] = e->cls;
	out[1] = e->shape;
	wr_u16(&out[2], e->input_id);
	wr_u16(&out[4], e->position);
	wr_u16(&out[6], e->x);
	wr_u16(&out[8], e->y);
	wr_u16(&out[10], e->w);
	wr_u16(&out[12], e->h);
	wr_u16(&out[14], (uint16_t)e->rot);
	wr_u16(&out[16], e->rotx);
	wr_u16(&out[18], e->roty);
}

/* How many entries from @p start this page carries: what is left, capped by
 * what fits the budget after the header and by the one-byte count. */
static size_t page_count(uint16_t total, uint16_t start, size_t budget)
{
	size_t remaining = (start < total) ? (size_t)(total - start) : 0U;
	size_t fit = (budget - REMAPPR_INPUT_LAYOUT_HDR_LEN) /
		     REMAPPR_INPUT_LAYOUT_ENTRY_LEN;

	if (fit > UINT8_MAX) {
		fit = UINT8_MAX;
	}
	return remaining < fit ? remaining : fit;
}

int remappr_input_layout_page(const struct remappr_input_layout_ops *ops,
			      void *user, uint16_t start, uint8_t *buf,
			      size_t budget, size_t *len)
{
	if (budget < REMAPPR_INPUT_LAYOUT_HDR_LEN) {
		return -ENOSPC;
	}

	uint16_t total = ops->count(user);
	size_t count = page_count(total, start, budget);

	if (count == 0U && start < total) {
		return -ENOSPC; /* not even one entry fits */
	}

	buf[0] = REMAPPR_INPUT_LAYOUT_VERSION;
	buf[1] = (ops->form != NULL) ? ops->form(user)
				     : (uint8_t)REMAPPR_INPUT_FORM_PERSONALITY;
	wr_u16(&buf[2], total);
	wr_u16(&buf[4], start);
	buf[6] = (uint8_t)count;

	uint8_t *p = &buf[REMAPPR_INPUT_LAYOUT_HDR_LEN];

	for (size_t i = 0; i < count; i++) {
		struct remappr_input_entry e = {0};

		if (ops->get(user, (uint16_t)(start + i), &e) != 0) {
			return -EIO; /* count() over-reported */
		}
		remappr_input_layout_put_entry(p, &e);
		p += REMAPPR_INPUT_LAYOUT_ENTRY_LEN;
	}

	*len = REMAPPR_INPUT_LAYOUT_HDR_LEN + count * REMAPPR_INPUT_LAYOUT_ENTRY_LEN;
	return 0;
}

/* ---- Table source: keymap positions, then the declared inputs ---------- */

static void entry_from_def(const struct remappr_input_def *d,
			   struct remappr_input_entry *out)
{
	out->cls = d->cls;
	out->shape = d->shape;
	out->position = d->position;
	out->x = d->x;
	out->y = d->y;
	out->w = d->w;
	out->h = d->h;
	out->rot = d->rot;
	out->rotx = d->rotx;
	out->roty = d->roty;
}

/* Ordinal of declared input @p d within its class: the keymap's keys count
 * ahead of any declared KEY, then the declared inputs before it. */
static uint16_t def_ordinal(const struct remappr_input_table *t, uint16_t d)
{
	uint8_t cls = t->defs[d].cls;
	uint16_t n = (cls == REMAPPR_INPUT_CLASS_KEY) ? t->key_count : 0U;

	for (uint16_t j = 0; j < d; j++) {
		n += (t->defs[j].cls == cls) ? 1U : 0U;
	}
	return n;
}

static int key_entry(const struct remappr_input_table *t, uint16_t pos,
		     struct remappr_input_entry *out)
{
	struct remappr_input_def g = {
		.cls = REMAPPR_INPUT_CLASS_KEY,
		.shape = REMAPPR_INPUT_SHAPE_KEY,
	};

	if (t->key_geom == NULL || t->key_geom(t->key_user, pos, &g) != 0) {
		return -EINVAL;
	}
	entry_from_def(&g, out);
	out->cls = REMAPPR_INPUT_CLASS_KEY; /* a keymap position is a key */
	out->position = pos;
	out->input_id = remappr_input_id(REMAPPR_INPUT_CLASS_KEY, pos);
	return 0;
}

static uint8_t table_form(void *user)
{
	const struct remappr_input_table *t = user;

	return t->form;
}

static uint16_t table_count(void *user)
{
	const struct remappr_input_table *t = user;
	uint32_t n = (uint32_t)t->key_count + t->def_count;

	return (n > UINT16_MAX) ? UINT16_MAX : (uint16_t)n;
}

static int table_get(void *user, uint16_t idx, struct remappr_input_entry *out)
{
	const struct remappr_input_table *t = user;

	if (idx < t->key_count) {
		return key_entry(t, idx, out);
	}

	uint16_t d = (uint16_t)(idx - t->key_count);

	if (d >= t->def_count) {
		return -EINVAL;
	}
	entry_from_def(&t->defs[d], out);

	const int rank = (t->defs[d].part != NULL && t->part_ordinal != NULL)
				 ? t->part_ordinal(t->defs[d].part)
				 : -1;

	out->input_id = remappr_input_id(t->defs[d].cls,
					 (rank >= 0) ? (uint16_t)rank : def_ordinal(t, d));
	if (t->defs[d].press_code != 0U && t->code_position != NULL) {
		const int pos = t->code_position(t->key_user, t->defs[d].press_code);

		if (pos >= 0) {
			out->position = (uint16_t)pos; /* its push is that key */
		}
	}
	return 0;
}

const struct remappr_input_layout_ops remappr_input_table_ops = {
	.form = table_form,
	.count = table_count,
	.get = table_get,
};
