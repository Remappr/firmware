/*
 * &light: run a lighting action.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void light_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Momentary lighting verb; fired on press via the app sink. */
	if (e->lighting_cb != NULL) {
		struct remappr_lighting_event lev = {
			.action = (uint8_t)bh->tap,
			.target = (uint8_t)bh->hold,
			.hue = bh->tapping_term_ms,
			.sat = (uint8_t)bh->quick_tap_ms,
			.val = (uint8_t)bh->require_prior_idle_ms,
		};

		e->lighting_cb(e->lighting_user, &lev);
	}
}
