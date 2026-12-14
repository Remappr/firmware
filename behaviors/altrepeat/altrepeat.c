/*
 * &altrepeat: send the opposite of the last key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/behavior_api.h>

/* &altrepeat (§5.2-D): the directional "opposite" of a usage. Symmetric — each
 * pair maps both ways; returns 0 when the key has no alternate. This table is
 * the extension point for more reversible keys. */
static uint8_t alt_repeat_of(uint8_t usage)
{
	static const uint8_t pairs[][2] = {
		{0x4FU, 0x50U}, /* Right     <-> Left      */
		{0x52U, 0x51U}, /* Up        <-> Down      */
		{0x4BU, 0x4EU}, /* Page Up   <-> Page Down */
		{0x4AU, 0x4DU}, /* Home      <-> End       */
		{0x2AU, 0x4CU}, /* Backspace <-> Delete    */
	};

	for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
		if (pairs[i][0] == usage) {
			return pairs[i][1];
		}
		if (pairs[i][1] == usage) {
			return pairs[i][0];
		}
	}
	return 0U;
}

static inline void altrepeat_press(struct remappr_engine *e, uint16_t pos,
				const struct remappr_behavior *bh,
				const struct eng_press *ctx)
{
	(void)ctx;
	/* Emit the directional opposite of the last emitted key (§5.2-D), with
	 * the mods that were live alongside it, held by this position. */
	uint8_t alt = alt_repeat_of(e->last_usage);
	uint8_t mods = e->last_mods;
	struct remappr_pos_state *ps = &e->pos[pos];

	(void)bh;
	eng_consume_sticky_layer(e);
	if (alt == 0U) {
		return;
	}
	if (mods != 0U) {
		e->held_mods |= mods;
		ps->out_mods = (uint8_t)(ps->out_mods | mods);
		ps->has_output = true;
	}
	eng_output_usage(e, pos, alt);
}
