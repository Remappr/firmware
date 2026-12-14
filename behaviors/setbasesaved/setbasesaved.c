/*
 * &setbasesaved: change the base layer and save it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void setbasesaved_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Set the base layer like &setbase, then signal the app to persist it. */
	if (!eng_layer_valid(e, bh->hold)) {
		return;
	}
	e->base_layer = (uint8_t)bh->hold;
	if (e->base_persist_cb != NULL) {
		e->base_persist_cb(e->base_persist_user, (uint8_t)bh->hold);
	}
}
