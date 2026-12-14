/*
 * &autocorrect: control on-device autocorrect.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void autocorrect_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Toggle the on-device autocorrect flag; signal the new state (§5.2-E). */
	e->autocorrect_enabled =
		lock_apply(e->autocorrect_enabled, (uint8_t)bh->tap);
	if (e->autocorrect_cb != NULL) {
		e->autocorrect_cb(e->autocorrect_user, e->autocorrect_enabled);
	}
}
