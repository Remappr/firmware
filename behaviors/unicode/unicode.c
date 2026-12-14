/*
 * &unicode: type a Unicode character.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void unicode_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	/* Type a Unicode codepoint (§5.2-E). The sink callback fires first
	 * as an observer (an app may log it or run its own input method);
	 * then the engine types the configured host sequence, which is a
	 * no-op while the mode is REMAPPR_UNICODE_NONE. */
	eng_consume_sticky_layer(e);
	if (e->unicode_cb != NULL) {
		e->unicode_cb(e->unicode_user, (uint32_t)bh->tap);
	}
	eng_unicode_emit(e, pos, bh->tap);
}
