/*
 * &keylock: lock a key down until it is pressed again.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

static void toggle_key(struct remappr_engine *e, uint8_t usage)
{
	if (usage == 0U) {
		return;
	}
	if (REMAPPR_USAGE_IS_MOD(usage)) {
		uint8_t bit = REMAPPR_USAGE_MOD_BIT(usage);

		if ((e->toggled_mods & bit) != 0U) {
			e->held_mods = (uint8_t)(e->held_mods & ~bit);
			e->toggled_mods = (uint8_t)(e->toggled_mods & ~bit);
		} else {
			e->held_mods |= bit;
			e->toggled_mods = (uint8_t)(e->toggled_mods | bit);
		}
	} else {
		for (uint8_t i = 0; i < e->toggled_key_count; i++) {
			if (e->toggled_keys[i] == usage) {
				remappr_kbd_set_key(&e->out, usage, false);
				e->toggled_keys[i] =
					e->toggled_keys[--e->toggled_key_count];
				eng_emit(e);
				return;
			}
		}
		/* Refuse a lock the pool cannot track: an untracked key could
		 * never be toggled back up nor cleared on a config flush. */
		if (e->toggled_key_count >= REMAPPR_BEHAVIOR_MACRO_HELD) {
			return;
		}
		remappr_kbd_set_key(&e->out, usage, true);
		e->toggled_keys[e->toggled_key_count++] = usage;
	}
	eng_emit(e);
}

static inline void keylock_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	(void)pos;
	eng_consume_sticky_layer(e);
	toggle_key(e, (uint8_t)bh->tap);
}
