/*
 * &output: change the output route or profile.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void output_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Momentary connectivity action; fired on press via the app sink. */
	if (e->output_cb != NULL) {
		e->output_cb(e->output_user,
			     (enum remappr_output_action)bh->tap,
			     (uint8_t)bh->hold);
	}
}
