/*
 * &autolayer: turn a layer on while the pointer moves.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static inline void autolayer_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	/* Toggle the auto mouse-layer (§5.2-B). Turning it off pops the layer
	 * if it is currently active. */
	if (!eng_layer_valid(e, bh->hold)) {
		return;
	}
	if (e->auto_layer_on && e->auto_layer == (uint8_t)bh->hold) {
		e->auto_layer_on = false;
		if (e->auto_layer_pushed) {
			eng_layer_pop(e, e->auto_layer);
			e->auto_layer_pushed = false;
		}
	} else {
		e->auto_layer = (uint8_t)bh->hold;
		e->auto_layer_on = true;
	}
}

/* Pop the auto mouse-layer once the pointer has been idle. */
static inline bool autolayer_tick(struct remappr_engine *e, uint32_t now)
{
	if (!e->auto_layer_on || !e->auto_layer_pushed ||
	    !eng_due(now, e->auto_layer_deadline_us)) {
		return false;
	}
	eng_layer_pop(e, e->auto_layer);
	e->auto_layer_pushed = false;
	return true;
}

static inline bool autolayer_deadline(const struct remappr_engine *e, uint32_t *due)
{
	*due = e->auto_layer_deadline_us;
	return e->auto_layer_on && e->auto_layer_pushed;
}
