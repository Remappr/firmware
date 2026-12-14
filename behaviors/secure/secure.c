/*
 * &secure: lock input until unlocked.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void secure_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Lock / unlock key input (§5.2-I). Reached even while locked. */
	e->secure_locked = lock_apply(e->secure_locked, (uint8_t)bh->tap);
}
