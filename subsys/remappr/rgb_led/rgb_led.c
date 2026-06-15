/*
 * Remappr RGB LED service (§7, M10b) — drives the pure lib/rgb renderer onto a
 * real LED strip over the node-bus downstream CONTROL plane.
 *
 * The main calls remappr_rgb_led_set(): the state is stamped with the §9 cluster
 * clock and flooded as one RGB_SYNC verb. Every node's control sink latches it,
 * and a periodic work item renders each pixel from the shared (state, cluster
 * time) so the whole cluster stays in phase — no per-pixel streaming on the bus.
 *
 * The chosen `remappr,led-strip` device is optional: a stripless node (or
 * native_sim) still latches state and runs the render math, it just skips the
 * hardware push, keeping the path unit-testable.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>

#include <remappr/rgb_led.h>
#include <remappr/rgb.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>

LOG_MODULE_REGISTER(remappr_rgb_led, CONFIG_REMAPPR_RGB_LED_LOG_LEVEL);

/* Latched cluster RGB state — written by the control sink / set(), read by the
 * render work. Both run in thread context but on different threads, so guard the
 * struct with a spinlock (copies are tiny). */
static struct k_spinlock        rgb_lock;
static struct remappr_rgb_sync  rgb_state;
static bool                     rgb_have;
static bool                     rgb_inited;

/* Chosen LED strip, NULL when absent / not ready (stripless node, native_sim). */
static const struct device     *rgb_strip;
static uint16_t                 rgb_count;
static struct led_rgb           rgb_pixels[CONFIG_REMAPPR_RGB_LED_MAX];

static struct k_work_delayable  rgb_dwork;

/* ---- RGB_SYNC control-verb sink (§7) ------------------------------------- */

static void rgb_latch(const struct remappr_rgb_sync *s)
{
	k_spinlock_key_t key = k_spin_lock(&rgb_lock);

	rgb_state = *s;
	rgb_have = true;
	k_spin_unlock(&rgb_lock, key);
}

static void rgb_on_control(const struct remappr_ctrl_header *h,
			   const uint8_t *payload, void *user)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	/* This single sink fans in every downstream verb; apply only RGB_SYNC. */
	if (h->type != REMAPPR_PKT_RGB_SYNC || payload == NULL ||
	    h->len != REMAPPR_RGB_SYNC_LEN) {
		return;
	}
	if (remappr_rgb_sync_decode(payload, &s) != 0) {
		LOG_DBG("RGB_SYNC decode rejected (bad effect?)");
		return;
	}
	rgb_latch(&s);
}

/* ---- periodic render ----------------------------------------------------- */

static void rgb_render_work(struct k_work *w)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(w);

	if (remappr_rgb_led_current(&s) && rgb_strip != NULL && rgb_count > 0) {
		uint32_t now = remappr_node_bus_cluster_now_ms();

		for (uint16_t i = 0; i < rgb_count; i++) {
			struct remappr_rgb c =
				remappr_rgb_render(&s, i, rgb_count, now);

			rgb_pixels[i].r = c.r;
			rgb_pixels[i].g = c.g;
			rgb_pixels[i].b = c.b;
		}
		(void)led_strip_update_rgb(rgb_strip, rgb_pixels, rgb_count);
	}

	k_work_reschedule(&rgb_dwork, K_MSEC(CONFIG_REMAPPR_RGB_LED_FRAME_MS));
}

/* ---- public API ---------------------------------------------------------- */

int remappr_rgb_led_set(const struct remappr_rgb_sync *s)
{
	struct remappr_rgb_sync local;
	uint8_t body[REMAPPR_RGB_SYNC_LEN];
	int n;

	if (s == NULL || s->effect >= REMAPPR_RGB_EFFECT_COUNT) {
		return -EINVAL;
	}

	/* The originator owns the epoch: stamp it on the shared clock so every
	 * node phases the effect against the same origin (§7/§9). */
	local = *s;
	local.epoch_ms = remappr_node_bus_cluster_now_ms();

	n = remappr_rgb_sync_encode(&local, body);
	if (n < 0) {
		return n;
	}

	/* Flood it downstream; send_control also delivers to our own sink, which
	 * latches the state for this node's strip. */
	return remappr_node_bus_send_control(REMAPPR_PKT_RGB_SYNC,
					     REMAPPR_CTRL_BROADCAST, body,
					     REMAPPR_RGB_SYNC_LEN);
}

bool remappr_rgb_led_current(struct remappr_rgb_sync *out)
{
	k_spinlock_key_t key = k_spin_lock(&rgb_lock);
	bool have = rgb_have;

	if (have && out != NULL) {
		*out = rgb_state;
	}
	k_spin_unlock(&rgb_lock, key);
	return have;
}

int remappr_rgb_led_init(void)
{
	if (rgb_inited) {
		return 0;
	}

	remappr_node_bus_set_control_sink(rgb_on_control, NULL);

#if DT_HAS_CHOSEN(remappr_led_strip)
	rgb_strip = DEVICE_DT_GET(DT_CHOSEN(remappr_led_strip));
	if (!device_is_ready(rgb_strip)) {
		LOG_WRN("chosen remappr,led-strip not ready — render disabled");
		rgb_strip = NULL;
	} else {
		size_t len = led_strip_length(rgb_strip);

		rgb_count = (len > 0 && len < CONFIG_REMAPPR_RGB_LED_MAX)
				    ? (uint16_t)len
				    : CONFIG_REMAPPR_RGB_LED_MAX;
		LOG_INF("RGB strip %s, %u px", rgb_strip->name, rgb_count);
	}
#else
	LOG_INF("no chosen remappr,led-strip — state-only (render disabled)");
#endif

	k_work_init_delayable(&rgb_dwork, rgb_render_work);
	k_work_reschedule(&rgb_dwork, K_MSEC(CONFIG_REMAPPR_RGB_LED_FRAME_MS));

	rgb_inited = true;
	return 0;
}
