/*
 * &syscontrol: send power, sleep or wake to the host.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void syscontrol_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	struct remappr_pos_state *ps = ctx->ps;

	/* GD System Control (power/sleep/wake). Two-edge like &consumer:
	 * assert the usage now, syscontrol_release updates the host when this
	 * position lifts. */
	eng_consume_sticky_layer(e);
	ps->out_sysctrl = true;
	ps->has_output = true;
	held_press(&e->held_sysctrl, pos, bh->tap, e->sysctrl_cb, e->sysctrl_user);
}

/* Owner-based: runs on every release and undoes only what this position holds. */
static inline void syscontrol_release(struct remappr_engine *e, uint16_t pos,
				  struct remappr_pos_state *ps)
{
	if (ps->out_sysctrl) {
		held_release(&e->held_sysctrl, pos, e->sysctrl_cb, e->sysctrl_user);
		ps->out_sysctrl = false;
	}
}
