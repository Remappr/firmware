/*
 * &multitap: pick a behavior by the tap count.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void multitap_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	eng_start_tapdance(e, pos, bh, ctx->ev->time_us);
}
