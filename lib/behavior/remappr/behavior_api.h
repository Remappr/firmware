/*
 * Remappr behavior package API: what a behaviors/<name>/<name>.c may use. The
 * engine includes each package into its own translation unit.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BEHAVIOR_API_H_
#define REMAPPR_BEHAVIOR_API_H_

#include "behavior_internal.h"

/** The press being handled, for handlers that need its timing. */
struct eng_press {
	const struct remappr_key_event *ev;
	struct remappr_pos_state *ps; /* the pressed position's state */
	uint32_t prev_input; /* input time before this press */
	bool have_prev;      /* prev_input is valid */
};

/**
 * Shared press of the tap-or-hold variants (&modtap, &layertap, &autoshift). A
 * quick re-press or fast typing is a plain tap. Otherwise the decision starts.
 */
static inline void eng_taphold_press(struct remappr_engine *e, uint16_t pos,
				     const struct remappr_behavior *bh,
				     const struct eng_press *ctx)
{
	const struct remappr_key_event *ev = ctx->ev;
	struct remappr_pos_state *ps = &e->pos[pos];
	uint32_t qt = MS_US(bh->quick_tap_ms);
	uint32_t ri = MS_US(bh->require_prior_idle_ms);

	/* quick_tap: re-press of this key within the window = tap. */
	if (bh->quick_tap_ms != 0U &&
	    (ev->time_us - ps->last_release_us) <= qt) {
		eng_consume_sticky_layer(e);
		eng_output_usage(e, pos, bh->tap);
		return;
	}
	/* require_prior_idle: typing fast suppresses the hold. */
	if (bh->require_prior_idle_ms != 0U && ctx->have_prev &&
	    (ev->time_us - ctx->prev_input) < ri) {
		eng_consume_sticky_layer(e);
		eng_output_usage(e, pos, bh->tap);
		return;
	}
	eng_start_pending(e, pos, bh, ev->time_us);
}

#endif /* REMAPPR_BEHAVIOR_API_H_ */
