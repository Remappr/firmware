/*
 * &guilock: block the GUI modifiers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void guilock_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Mask / unmask the GUI keys from the report (§5.2-I). */
	e->gui_locked = lock_apply(e->gui_locked, (uint8_t)bh->tap);
	eng_emit(e); /* the GUI mask may change a currently-held report */
}
