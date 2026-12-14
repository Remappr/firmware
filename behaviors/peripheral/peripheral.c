/*
 * &peripheral: run a peripheral action.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void peripheral_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Forward a peripheral verb to the app's driver sink (§5.2-J). */
	eng_consume_sticky_layer(e);
	if (e->peripheral_cb != NULL) {
		e->peripheral_cb(e->peripheral_user,
				 (enum remappr_peripheral_kind)bh->tap,
				 bh->hold);
	}
}
