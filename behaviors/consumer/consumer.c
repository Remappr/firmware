/*
 * &consumer: press a media key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void consumer_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	struct remappr_pos_state *ps = ctx->ps;

	/* Consumer-page media key. Assert the usage now; consumer_release
	 * updates the host when this position lifts. */
	eng_consume_sticky_layer(e);
	ps->out_consumer = true;
	ps->has_output = true;
	held_press(&e->held_consumer, pos, bh->tap, e->consumer_cb, e->consumer_user);
}

/* Owner-based: runs on every release and undoes only what this position holds. */
static inline void consumer_release(struct remappr_engine *e, uint16_t pos,
				  struct remappr_pos_state *ps)
{
	if (ps->out_consumer) {
		held_release(&e->held_consumer, pos, e->consumer_cb, e->consumer_user);
		ps->out_consumer = false;
	}
}
