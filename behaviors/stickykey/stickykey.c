/*
 * &stickykey: hold a key until the next key is released.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void stickykey_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* One-shot key (§5.2-A): pressed into the report now, released
	 * when the next key that consumes it lifts — sticky-mod
	 * semantics for an arbitrary usage. A modifier usage takes the
	 * sticky-mod path so &sk LSHIFT behaves exactly like &skm. */
	if (REMAPPR_USAGE_IS_MOD((uint8_t)bh->tap)) {
		e->sticky_mods = (uint8_t)(e->sticky_mods |
				 REMAPPR_USAGE_MOD_BIT((uint8_t)bh->tap));
		e->sticky_armed = true;
		eng_sticky_arm_deadline(e, bh);
	} else if ((uint8_t)bh->tap != 0U) {
		e->sticky_usage = (uint8_t)bh->tap;
		remappr_kbd_set_key(&e->out, e->sticky_usage, true);
		e->sticky_armed = true;
		eng_sticky_arm_deadline(e, bh);
		eng_emit(e);
	}
}
