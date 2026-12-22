/*
 * Node lighting (see node_lighting.h): the lighting tables of the config and the
 * lighting verbs, onto the LED service.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/rgb_led.h>
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
#include <remappr/config_blob.h>
#include <remappr/config_consumer.h>
#include <remappr/device_config.h>
#endif

#include "node_lighting.h"
#include "node_safe_mode.h"
#include "node_sinks.h"

LOG_MODULE_REGISTER(remappr_node_lighting, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)

/* The per-key map decoded from the config (TBL_RGB), in the function's cells.
 * Local to this node, never flooded. NULL until node_lighting_boot(). */
static struct remappr_rgb *cells;
static uint32_t cells_cap;
static struct remappr_rgb_keymap map;

static void lighting_apply(const uint8_t *blob, size_t len)
{
	if (cells == NULL) {
		return; /* the boot load: node_lighting_boot() applies it, links up */
	}
	/* The decode rewrites the map IN PLACE while the LED render work reads it on
	 * its own thread. Unpublish first: set_keymap(NULL) returns only once no
	 * frame is still reading the old map. */
	remappr_rgb_led_set_keymap(NULL);
	if (blob == NULL) {
		return;
	}
	if (remappr_config_decode_rgb(blob, len, cells, cells_cap, &map) == REMAPPR_CONFIG_OK &&
	    map.colors != NULL) {
		remappr_rgb_led_set_keymap(&map);
		LOG_INF("Per-key RGB map active (%u layers x %u keys)", map.num_layers,
			map.num_positions);
	}
	/* else: no per-key table (or decode failed): stay on effects. */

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

/* Every COMMIT, and a return to the defaults. */
REMAPPR_CONFIG_CONSUMER_DEFINE(node_tbl_lighting, NULL, lighting_apply);

static void config_apply(struct remappr_rgb *colors, uint32_t cap)
{
	const uint8_t *blob = NULL;
	size_t len = 0U;

	cells = colors;
	cells_cap = cap;
	/* Recovery: the stored config is the suspect, so effects only. */
	if (node_recovery() || remappr_device_config_load(&blob, &len) != 0) {
		return;
	}
	lighting_apply(blob, len);
}

#else

static inline void config_apply(struct remappr_rgb *colors, uint32_t cap)
{
	ARG_UNUSED(colors);
	ARG_UNUSED(cap);
}

#endif /* CONFIG_REMAPPR_DEVICE_CONFIG */

void node_lighting_boot(struct remappr_rgb *colors, uint32_t cap)
{
	config_apply(colors, cap);

	/* Seed a default effect so the strip is visibly alive on boot even with
	 * no pushed config. A per-key map (when present) takes render priority,
	 * so this only shows on a fresh / config-less node. Skipped when a state is
	 * already latched (a cluster RGB_SYNC that arrived once the node bus came
	 * up), which must not be overridden and re-flooded by this default. */
	if (!remappr_rgb_led_current(NULL)) {
		const struct remappr_rgb_sync boot_fx = {
			.effect = REMAPPR_RGB_RAINBOW,
			.hue = 0U,
			.sat = 255U,
			.val = 24U, /* dim default: a strip at full is bright and draws a lot */
			.speed = 2U, /* ~5 s per full hue cycle (phase = dt*(speed+1)>>6) */
		};

		(void)remappr_rgb_led_set(&boot_fx);
	}
}

void node_lighting_follow(uint8_t layer)
{
	static uint8_t last;

	if (layer != last) {
		last = layer;
		remappr_rgb_led_set_layer(layer);
	}
}

/* Step size for the relative lighting verbs (hue/sat/val/speed nudges). */
#define RGB_STEP 16U

static uint8_t rgb_add_sat(uint8_t v, uint8_t step)
{
	return (v > (uint8_t)(255U - step)) ? 255U : (uint8_t)(v + step);
}

static uint8_t rgb_sub_sat(uint8_t v, uint8_t step)
{
	return (v < step) ? 0U : (uint8_t)(v - step);
}

/* Drive the §7 RGB effect state. A per-key static map (when
 * present) takes render priority over effects, so effect verbs may not be
 * visible on a per-key-mapped node — the verb still latches. `target` selects
 * the board's LED zone for that lighting role (see remappr,led-zone); a board
 * declaring no zones drives its whole strip from every target. */
void node_lighting_action(void *user, const struct remappr_lighting_event *ev)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (!remappr_rgb_led_current_target(ev->target, &s)) {
		s = (struct remappr_rgb_sync){ .effect = REMAPPR_RGB_SOLID,
					       .hue = 0U, .sat = 255U,
					       .val = 128U, .speed = 2U };
	}

	switch (ev->action) {
	case REMAPPR_LIGHT_OFF:
		s.effect = REMAPPR_RGB_OFF;
		break;
	case REMAPPR_LIGHT_ON:
		if (s.effect == REMAPPR_RGB_OFF) {
			s.effect = REMAPPR_RGB_SOLID;
		}
		break;
	case REMAPPR_LIGHT_TOGGLE:
		s.effect = (s.effect == REMAPPR_RGB_OFF) ? REMAPPR_RGB_SOLID
							 : REMAPPR_RGB_OFF;
		break;
	case REMAPPR_LIGHT_BRI_UP:
		s.val = rgb_add_sat(s.val, RGB_STEP);
		break;
	case REMAPPR_LIGHT_BRI_DOWN:
		s.val = rgb_sub_sat(s.val, RGB_STEP);
		break;
	case REMAPPR_LIGHT_HUE_UP:
		s.hue = (uint8_t)(s.hue + RGB_STEP); /* hue wraps the circle */
		break;
	case REMAPPR_LIGHT_HUE_DOWN:
		s.hue = (uint8_t)(s.hue - RGB_STEP);
		break;
	case REMAPPR_LIGHT_SAT_UP:
		s.sat = rgb_add_sat(s.sat, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SAT_DOWN:
		s.sat = rgb_sub_sat(s.sat, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SPEED_UP:
		s.speed = rgb_add_sat(s.speed, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SPEED_DOWN:
		s.speed = rgb_sub_sat(s.speed, RGB_STEP);
		break;
	case REMAPPR_LIGHT_EFFECT_NEXT:
		s.effect = (uint8_t)((s.effect + 1U) % REMAPPR_RGB_EFFECT_COUNT);
		break;
	case REMAPPR_LIGHT_EFFECT_PREV:
		s.effect = (s.effect == 0U)
				   ? (uint8_t)(REMAPPR_RGB_EFFECT_COUNT - 1U)
				   : (uint8_t)(s.effect - 1U);
		break;
	case REMAPPR_LIGHT_CYCLE:
		s.effect = REMAPPR_RGB_CYCLE;
		break;
	case REMAPPR_LIGHT_COLOR:
		/* canonical hue 0..360, sat/val 0..100 -> 0..255 */
		s.effect = REMAPPR_RGB_SOLID;
		s.hue = (uint8_t)(((uint32_t)ev->hue * 255U) / 360U);
		s.sat = (uint8_t)(((uint32_t)ev->sat * 255U) / 100U);
		s.val = (uint8_t)(((uint32_t)ev->val * 255U) / 100U);
		break;
	case REMAPPR_LIGHT_SET:
		s.val = (uint8_t)(((uint32_t)ev->val * 255U) / 100U);
		break;
	default:
		break;
	}

	LOG_INF("Lighting sink: target=%u action=%u -> effect=%u hue=%u sat=%u val=%u",
		ev->target, ev->action, s.effect, s.hue, s.sat, s.val);

	/* Routed per target: on a board that declares `remappr,led-zone` nodes the
	 * action lands on that role's slice of the strip; on a board that declares
	 * none, every target is the whole strip (the pre-zone behavior). A target
	 * with no zone on THIS board reports -ENODEV and is dropped rather than
	 * lighting another role's LEDs. */
	int rc = remappr_rgb_led_set_target(ev->target, &s);

	if (rc == -ENODEV) {
		LOG_DBG("No LED zone for lighting target %u on this board",
			ev->target);
	}
}
