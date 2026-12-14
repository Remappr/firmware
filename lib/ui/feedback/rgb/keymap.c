/*
 * Remappr per-key static RGB map (architecture plan §7 per-key RGB, M12.5). See
 * lib/ui/include/remappr/rgb.h. Pure C, integer only — the app authors literal RGB888
 * per key (per layer), the compiler packs it into the config blob's TBL_RGB,
 * and every node renders its own keys locally from the resident map. Unlike a
 * synced effect there is nothing to flood: the map is already on the node.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/rgb.h>

struct remappr_rgb remappr_rgb_keymap_color(const struct remappr_rgb_keymap *km,
					    uint8_t layer, uint16_t position)
{
	const struct remappr_rgb off = {0, 0, 0};

	if (km == NULL || km->colors == NULL || position >= km->num_positions) {
		return off;
	}
	/* A flat (non-per-layer) map shows the same colors on every active layer:
	 * collapse the lookup onto layer 0. */
	if (!km->per_layer) {
		layer = 0U;
	} else if (layer >= km->num_layers) {
		return off;
	}
	return km->colors[(size_t)layer * km->num_positions + position];
}

struct remappr_rgb remappr_rgb_keymap_render(const struct remappr_rgb_keymap *km,
					     uint8_t layer, uint16_t index,
					     uint8_t val)
{
	struct remappr_rgb c = remappr_rgb_keymap_color(km, layer, index);

	/* Master-brightness scale: 255 leaves the authored color untouched. */
	if (val != 255U) {
		c.r = (uint8_t)((c.r * val) / 255U);
		c.g = (uint8_t)((c.g * val) / 255U);
		c.b = (uint8_t)((c.b * val) / 255U);
	}
	return c;
}
