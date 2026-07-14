/*
 * Remappr RGB LED service (§7, M10b; per-key RGB §7/M12.5) — drives the pure
 * lib/rgb renderer onto real LEDs through a pluggable output backend.
 *
 * A periodic work item renders each pixel and pushes it to the bound backend
 * (addressable strip or RGB controller IC — see rgb_be_*.c). Two render modes:
 *
 *   - per-key static map: when a map is installed (decoded from the config
 *     blob's TBL_RGB), each LED takes its authored color for the active layer,
 *     scaled by master brightness. The map is LOCAL — nothing is flooded.
 *   - synced effect: otherwise the cluster-synced effect state (§7) is rendered
 *     against the shared clock. With REMAPPR_RGB_LED_SYNC the state arrives or
 *     is flooded over the node bus; standalone it is driven locally off uptime.
 *
 * With no device bound (native_sim / headless node) the render math still runs;
 * only the backend push is skipped, keeping the path unit-testable.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/rgb_led.h>
#include <remappr/rgb.h>

#if defined(CONFIG_REMAPPR_RGB_LED_SYNC)
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#endif

LOG_MODULE_REGISTER(remappr_rgb_led, CONFIG_REMAPPR_RGB_LED_LOG_LEVEL);

/* Shared state, written by set()/the control sink/the per-key setters, read by
 * the render work. Tiny copies under a spinlock. */
static struct k_spinlock rgb_lock;

/* Synced effect state. */
static struct remappr_rgb_sync rgb_state;
static bool                    rgb_have;

/* Per-key static map (NULL => render the effect instead). */
static const struct remappr_rgb_keymap *rgb_keymap;
static uint8_t                          rgb_layer;
static uint8_t                          rgb_master = 255U;

static bool rgb_inited;

/* Bound output backend + its reported LED count, and the render scratch. */
static const struct remappr_rgb_backend *rgb_be;
static uint16_t          rgb_count;
static struct remappr_rgb rgb_pixels[CONFIG_REMAPPR_RGB_LED_MAX];

static struct k_work_delayable rgb_dwork;

/* Shared clock: cluster time when synced, local uptime standalone. */
static uint32_t rgb_now_ms(void)
{
#if defined(CONFIG_REMAPPR_RGB_LED_SYNC)
	return remappr_node_bus_cluster_now_ms();
#else
	return k_uptime_get_32();
#endif
}

#if defined(CONFIG_REMAPPR_RGB_LED_SYNC)
/* ---- RGB_SYNC control-verb sink (§7) ------------------------------------- */

/* Defined alongside its only caller (rgb_on_control): the latch writes the
 * RGB_SYNC state, so it has no purpose in a build without the sync sink. */
static void rgb_latch(const struct remappr_rgb_sync *s)
{
	K_SPINLOCK(&rgb_lock) {
		rgb_state = *s;
		rgb_have = true;
	}
}

static void rgb_on_control(const struct remappr_ctrl_header *h,
			   const uint8_t *payload, void *user)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (payload == NULL || h->len != REMAPPR_RGB_SYNC_LEN) {
		return;
	}
	if (remappr_rgb_sync_decode(payload, &s) != 0) {
		LOG_DBG("RGB_SYNC decode rejected (bad effect?)");
		return;
	}
	rgb_latch(&s);
}
#endif /* CONFIG_REMAPPR_RGB_LED_SYNC */

/* ---- periodic render ----------------------------------------------------- */

static void rgb_render_work(struct k_work *w)
{
	const struct remappr_rgb_keymap *km;
	struct remappr_rgb_sync s;
	uint8_t layer, master;
	bool have;

	ARG_UNUSED(w);

	/* The led-strip device can finish init AFTER the first probe (e.g. the
	 * module manager runs remappr_rgb_led_init() before the POST_KERNEL strip
	 * driver is ready). Re-probe here until it's ready so the strip comes alive
	 * without depending on a fixed init order. */
	if (rgb_be != NULL && rgb_count == 0U) {
		int n = rgb_be->probe();

		if (n > 0) {
			rgb_count = (n < CONFIG_REMAPPR_RGB_LED_MAX)
					    ? (uint16_t)n
					    : CONFIG_REMAPPR_RGB_LED_MAX;
			LOG_INF("RGB backend %s ready (late), %u LEDs",
				rgb_be->name, rgb_count);
		}
	}

	K_SPINLOCK(&rgb_lock) {
		km = rgb_keymap;
		layer = rgb_layer;
		master = rgb_master;
		s = rgb_state;
		have = rgb_have;
	}

	if (rgb_be != NULL && rgb_count > 0U) {
		if (km != NULL && km->colors != NULL) {
			/* Per-key: each LED renders its authored color (1:1 LED
			 * index = key position) for the active layer. */
			for (uint16_t i = 0; i < rgb_count; i++) {
				rgb_pixels[i] = remappr_rgb_keymap_render(
					km, layer, i, master);
			}
			(void)rgb_be->update(rgb_pixels, rgb_count);
		} else if (have) {
			uint32_t now = rgb_now_ms();

			for (uint16_t i = 0; i < rgb_count; i++) {
				rgb_pixels[i] = remappr_rgb_render(&s, i,
								   rgb_count, now);
			}
			(void)rgb_be->update(rgb_pixels, rgb_count);
		}
	}

	k_work_reschedule(&rgb_dwork, K_MSEC(CONFIG_REMAPPR_RGB_LED_FRAME_MS));
}

/* ---- public API ---------------------------------------------------------- */

int remappr_rgb_led_set(const struct remappr_rgb_sync *s)
{
	if (s == NULL || s->effect >= REMAPPR_RGB_EFFECT_COUNT) {
		return -EINVAL;
	}

#if defined(CONFIG_REMAPPR_RGB_LED_SYNC)
	{
		struct remappr_rgb_sync local = *s;
		uint8_t body[REMAPPR_RGB_SYNC_LEN];
		int n;

		/* The originator owns the epoch: stamp it on the shared clock so
		 * every node phases the effect against the same origin (§7/§9).
		 * But preserve the running effect's epoch across parameter nudges
		 * (brightness/hue/sat/speed) — re-stamping on every relative verb
		 * would restart the animation cluster-wide. Move the origin only
		 * when the effect itself changes (or none is latched yet). */
		{
			bool same;
			uint32_t prev_epoch;

			K_SPINLOCK(&rgb_lock) {
				same = rgb_have &&
				       rgb_state.effect == local.effect;
				prev_epoch = rgb_state.epoch_ms;
			}
			local.epoch_ms = same ? prev_epoch
					      : remappr_node_bus_cluster_now_ms();
		}
		n = remappr_rgb_sync_encode(&local, body);
		if (n < 0) {
			return n;
		}
		/* Flood downstream; send_control also delivers to our own sink. */
		return remappr_node_bus_send_control(REMAPPR_PKT_RGB_SYNC,
						     REMAPPR_CTRL_BROADCAST, body,
						     REMAPPR_RGB_SYNC_LEN);
	}
#else
	/* Standalone: latch directly off the local clock. Preserve the running
	 * effect's epoch across parameter nudges (brightness/hue/sat/speed) so a
	 * relative lighting verb does NOT restart the animation — re-stamp the
	 * clock only when the effect itself changes (or none is latched yet),
	 * which is the one case the phase origin must move. */
	{
		struct remappr_rgb_sync local = *s;

		K_SPINLOCK(&rgb_lock) {
			if (rgb_have && rgb_state.effect == local.effect) {
				local.epoch_ms = rgb_state.epoch_ms;
			} else {
				local.epoch_ms = k_uptime_get_32();
			}
			rgb_state = local;
			rgb_have = true;
		}
		return 0;
	}
#endif
}

bool remappr_rgb_led_current(struct remappr_rgb_sync *out)
{
	bool have;

	K_SPINLOCK(&rgb_lock) {
		have = rgb_have;
		if (have && out != NULL) {
			*out = rgb_state;
		}
	}
	return have;
}

void remappr_rgb_led_set_keymap(const struct remappr_rgb_keymap *km)
{
	K_SPINLOCK(&rgb_lock) {
		rgb_keymap = km;
	}
}

void remappr_rgb_led_set_layer(uint8_t layer)
{
	K_SPINLOCK(&rgb_lock) {
		rgb_layer = layer;
	}
}

void remappr_rgb_led_set_brightness(uint8_t val)
{
	K_SPINLOCK(&rgb_lock) {
		rgb_master = val;
	}
}

int remappr_rgb_led_init(void)
{
	if (rgb_inited) {
		return 0;
	}

#if defined(CONFIG_REMAPPR_RGB_LED_SYNC)
	(void)remappr_node_bus_add_control_handler(REMAPPR_PKT_RGB_SYNC,
						   rgb_on_control, NULL);
#endif

	rgb_be = remappr_rgb_backend();

	int n = rgb_be->probe();

	if (n > 0) {
		rgb_count = (n < CONFIG_REMAPPR_RGB_LED_MAX)
				    ? (uint16_t)n
				    : CONFIG_REMAPPR_RGB_LED_MAX;
		LOG_INF("RGB backend %s, %u LEDs", rgb_be->name, rgb_count);
	} else {
		rgb_count = 0U;
		LOG_INF("RGB backend %s not ready — render disabled (state-only)",
			rgb_be->name);
	}

	k_work_init_delayable(&rgb_dwork, rgb_render_work);
	k_work_reschedule(&rgb_dwork, K_MSEC(CONFIG_REMAPPR_RGB_LED_FRAME_MS));

	rgb_inited = true;
	return 0;
}
