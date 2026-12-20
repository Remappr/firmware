/*
 * Remappr keyboard_node — per-key RGB map decode + apply.
 *
 * Split from main.c (see kb_internal.h). Owns the per-key color map decoded from
 * the active config blob's TBL_RGB (§7/M12.5): rgb_apply_blob() hands a freshly
 * committed blob's colors to the LED service, rgb_apply_from_store() re-applies
 * whatever the active stored blob carries, and rgb_last_layer tracks the engine's
 * active layer so the run loop / boot seed only re-render on a layer change. The
 * effect-driven lighting sink (engine_lighting_action) stays with the behavior
 * sinks; this is just the config-blob -> per-key-map path.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR) && \
	defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH) && defined(CONFIG_REMAPPR_RGB_LED)

#include <remappr/config_store.h>
#include <remappr/device_config.h>
#include <remappr/config_blob.h>
#include <remappr/rgb_led.h>

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* Per-key RGB map decoded from the active config blob's TBL_RGB (§7/M12.5).
 * Colors are local to this node — no flood — so the LED service just renders
 * them for the engine's active layer. */
static struct remappr_rgb         rgb_colors[KB_CFG_CELLS_CAP];
static struct remappr_rgb_keymap  rgb_map;
uint8_t                           rgb_last_layer;

void rgb_apply_blob(const uint8_t *blob, size_t len)
{
	/* The decode rewrites rgb_colors/rgb_map IN PLACE while the LED render
	 * work reads them on its own thread. Unpublish first — set_keymap(NULL)
	 * returns only once no frame is still reading the old map — then decode,
	 * then publish the result. */
	remappr_rgb_led_set_keymap(NULL);
	if (remappr_config_decode_rgb(blob, len, rgb_colors,
				      ARRAY_SIZE(rgb_colors), &rgb_map) ==
		    REMAPPR_CONFIG_OK &&
	    rgb_map.colors != NULL) {
		remappr_rgb_led_set_keymap(&rgb_map);
		LOG_INF("Per-key RGB map active (%u layers x %u keys)",
			rgb_map.num_layers, rgb_map.num_positions);
	}
	/* else: no per-key table (or decode failed) — stay on effects. */

	/* TBL_LIGHTING: each target's boot state (device JSON v2 F6). A target
	 * with no zone on this board is dropped by the LED service. */
	struct remappr_lighting_default ld[REMAPPR_LIGHT_TARGET_LAST + 1];
	uint8_t n = 0U;

	if (remappr_config_decode_lighting(blob, len, ld, ARRAY_SIZE(ld), &n) !=
	    REMAPPR_CONFIG_OK) {
		LOG_WRN("Lighting defaults not applied (bad TBL_LIGHTING)");
		return;
	}
	for (uint8_t i = 0; i < n; i++) {
		const struct remappr_rgb_sync s = {
			.effect = ld[i].effect, .hue = ld[i].hue, .sat = ld[i].sat,
			.val = ld[i].val, .speed = ld[i].speed,
		};

		(void)remappr_rgb_led_set_target(ld[i].target, &s);
	}
}

/* Apply whatever per-key map the currently-active stored blob carries. */
void rgb_apply_from_store(void)
{
	const uint8_t *buf;
	size_t len;

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	if (kb_safe_mode) {
		/* Recovery: the store's active blob is the suspect config, so none of
		 * its tables run — effects only. */
		remappr_rgb_led_set_keymap(NULL);
		return;
	}
#endif

	if (remappr_device_config_load(&buf, &len) == 0) {
		rgb_apply_blob(buf, len);
	} else {
		remappr_rgb_led_set_keymap(NULL);
	}
}

#endif /* HID && BEHAVIOR && CONFIG_STORE_FLASH && RGB_LED */
