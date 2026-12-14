/*
 * &leader: start a leader sequence.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void leader_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	/* Open leader capture; the following keys form the sequence. */
	eng_start_leader(e, pos, bh, ctx->ev->time_us);
}
