/*
 * &system: run a device system action.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void system_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Momentary device action; fired on press via the app sink. */
	if (e->system_cb != NULL) {
		e->system_cb(e->system_user,
			     (enum remappr_system_action)bh->tap);
	}
}
