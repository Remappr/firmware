/*
 * &recordmacro: record a macro into a slot.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void recordmacro_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)pos;
	(void)ctx;
	/* Toggle recording into a dynamic-macro slot (§5.2-D). */
	eng_dynmacro_record(e, (uint8_t)bh->tap);
}
