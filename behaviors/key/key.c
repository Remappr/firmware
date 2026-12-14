/*
 * &key: press a key, or its key override when one matches.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

/*
 * Key overrides (§43.5). On a plain KEY press, scan the
 * override table: the first rule whose trigger usage + mod predicate (all
 * trigger_mods held, no negative_mods held) + layer gate matches emits its
 * replacement instead. The replacement usage, the added replacement_mods, and
 * the suppressed_mods are all owned by this position (out_usage / out_mods /
 * morph_suppress), so release_pos_output retracts them together on key-up.
 * Returns true when an override fired (the caller then skips the plain emit).
 */
static bool apply_key_override(struct remappr_engine *e, uint16_t pos,
			       uint8_t usage)
{
	const struct remappr_keymap *km = e->km;
	uint8_t mods = (uint8_t)(e->held_mods | e->sticky_mods);
	uint8_t layer = active_layer_now(e);

	/* Built without the key-override family: no rule ever fires. */
	if (!REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES || km->key_overrides == NULL ||
	    usage == 0U) {
		return false;
	}

	for (uint8_t i = 0; i < km->num_key_overrides; i++) {
		const struct remappr_key_override *ko = &km->key_overrides[i];
		struct remappr_pos_state *ps = &e->pos[pos];

		if (ko->trigger != usage) {
			continue;
		}
		if ((mods & ko->trigger_mods) != ko->trigger_mods) {
			continue;
		}
		if ((mods & ko->negative_mods) != 0U) {
			continue;
		}
		/* The mask is u16: a layer >= 16 can never be named by it (and a
		 * shift by >= 32 would be undefined). */
		if (ko->layers != 0U &&
		    (layer >= 16U || (ko->layers & (1U << layer)) == 0U)) {
			continue;
		}

		/* Own the output so this position's release cleans it all up. */
		ps->has_output = true;
		if (ko->suppressed_mods != 0U) {
			ps->morph_suppress = ko->suppressed_mods;
			e->suppress_mods =
				(uint8_t)(e->suppress_mods | ko->suppressed_mods);
		}
		if (ko->replacement_mods != 0U) {
			e->held_mods |= ko->replacement_mods;
			ps->out_mods =
				(uint8_t)(ps->out_mods | ko->replacement_mods);
		}
		/* Set mods/suppression first so the emit shows the replacement
		 * with its final modifier picture in one report. */
		eng_output_usage(e, pos, ko->replacement);
		return true;
	}
	return false;
}

static inline void key_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	eng_consume_sticky_layer(e);
	if (!apply_key_override(e, pos, (uint8_t)bh->tap)) {
		eng_output_usage(e, pos, bh->tap);
	}
}
