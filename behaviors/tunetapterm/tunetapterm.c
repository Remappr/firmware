/*
 * &tunetapterm: change the tap and hold time.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void tunetapterm_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)pos;
	(void)ctx;
	/* Runtime override of the tap/hold term (0 = back to keymap default). */
	eng_set_tap_term_override(e, bh->tap);
}
