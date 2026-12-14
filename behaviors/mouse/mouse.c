/*
 * &mouse: run a pointer action.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void mouse_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	struct remappr_pos_state *ps = ctx->ps;

	/* Press edge now; the matching release edge fires from
	 * mouse_release when this position lifts. */
	eng_consume_sticky_layer(e);
	ps->mouse_op = (uint8_t)bh->tap;
	ps->mouse_code = (uint8_t)bh->hold;
	ps->out_mouse = true;
	ps->has_output = true;
	if (e->mouse_cb != NULL) {
		e->mouse_cb(e->mouse_user, (enum remappr_mouse_op)bh->tap,
			    (uint8_t)bh->hold, true);
	}
}

/* Owner-based: runs on every release and undoes only what this position holds. */
static inline void mouse_release(struct remappr_engine *e, uint16_t pos,
				  struct remappr_pos_state *ps)
{
	(void)pos;
	if (ps->out_mouse) {
		if (e->mouse_cb != NULL) {
			e->mouse_cb(e->mouse_user,
				    (enum remappr_mouse_op)ps->mouse_op,
				    ps->mouse_code, false);
		}
		ps->out_mouse = false;
	}
}
