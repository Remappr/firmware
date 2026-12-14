/*
 * Remappr RGB LED service (§7, M10b; per-key RGB §7/M12.5) — drives the pure
 * lib/rgb renderer onto real LEDs through a pluggable output backend.
 *
 * A work item renders each pixel and pushes it to the bound backend
 * (addressable strip or RGB controller IC — see rgb_be_*.c). It runs every
 * frame only while the frame animates; a static frame is pushed once, then
 * the loop sleeps until a setter changes the frame (or the static re-push is
 * due). Two render modes:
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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>

#include <remappr/rgb_led.h>
#include <remappr/rgb.h>
#if defined(CONFIG_REMAPPR_BATTERY_SVC)
#include <remappr/battery_svc.h>
#endif

#if defined(CONFIG_REMAPPR_RGB_LED_SYNC)
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#endif

LOG_MODULE_REGISTER(remappr_rgb_led, CONFIG_REMAPPR_RGB_LED_LOG_LEVEL);

/* Shared state, written by set()/the control sink/the per-key setters, read by
 * the render work. Tiny copies under a spinlock. rgb_gen bumps on every change
 * that can alter a frame, so the render can skip re-pushing a static frame. */
static struct k_spinlock rgb_lock;
static uint32_t          rgb_gen;

/* Synced effect state (zone 0 / whole device). */
static struct remappr_rgb_sync rgb_state;
static bool                    rgb_have;

/* ---- lighting zones (§5.2-G) ---------------------------------------------
 *
 * A board splits its strip into per-target slices with `remappr,led-zone`
 * nodes. Declaring none — the normal case — leaves ONE implicit zone covering
 * the whole strip that every target drives, so a board that never heard of
 * zones renders exactly as before.
 *
 * The table is built from devicetree at compile time; `target` is the
 * enum remappr_light_target the zone serves (the binding's enum is in the same
 * order), and a length of 0 means "to the end of the strip" — which is how the
 * implicit zone tracks a strip whose length is only known after probe.
 */
#define RGB_ZONE_TARGETS 4 /* enum remappr_light_target */

struct rgb_zone {
	uint8_t  target;
	uint16_t offset;
	uint16_t length; /* 0 => to the end of the strip */
};

#define RGB_ZONE_ENTRY(node)                                                   \
	{                                                                      \
		.target = (uint8_t)DT_ENUM_IDX(node, target),                  \
		.offset = (uint16_t)DT_PROP(node, offset),                     \
		.length = (uint16_t)DT_PROP(node, length),                     \
	},

static const struct rgb_zone rgb_zones[] = {
	DT_FOREACH_STATUS_OKAY(remappr_led_zone, RGB_ZONE_ENTRY)
};

#define RGB_HAVE_ZONES (ARRAY_SIZE(rgb_zones) > 0)

/* Per-target effect state. Index 0 doubles as the whole-device state when the
 * board declares no zones (see rgb_target_state). */
static struct remappr_rgb_sync rgb_zone_state[RGB_ZONE_TARGETS];
static bool                    rgb_zone_have[RGB_ZONE_TARGETS];

/* The zone serving @p target, or NULL when the board declares none for it. */
static const struct rgb_zone *rgb_zone_of(uint8_t target)
{
	for (size_t i = 0; i < ARRAY_SIZE(rgb_zones); i++) {
		if (rgb_zones[i].target == target) {
			return &rgb_zones[i];
		}
	}
	return NULL;
}

/* Per-key static map (NULL => render the effect instead). The map's CONTENTS
 * are read by the render loop outside the spinlock, so the pointer is guarded by
 * a mutex the render holds for its whole per-key pass: set_keymap() returning
 * means no frame is still reading the previous map, and its owner may rewrite
 * it. */
K_MUTEX_DEFINE(rgb_km_mutex);
static const struct remappr_rgb_keymap *rgb_keymap;
static uint8_t                          rgb_layer;
static uint8_t                          rgb_master = 255U;
/* Level gauge over the effect (remappr_rgb_led_show_level), until gauge_until. */
static uint8_t                          rgb_gauge_pct;
static uint32_t                         rgb_gauge_until;
static bool                             rgb_gauge_on;
/* Output level the power level allows, percent (remappr_rgb_led_set_output_pct). */
static uint8_t                          rgb_output_pct = 100U;

static bool rgb_inited;
/* No LED device declared at all: the service is state-only for good. */
static bool rgb_no_device;

/* Bound output backend + its reported LED count, and the render scratch. */
static const struct remappr_rgb_backend *rgb_be;
static uint16_t          rgb_count;
static struct remappr_rgb rgb_pixels[CONFIG_REMAPPR_RGB_LED_MAX];

static struct k_work_delayable rgb_dwork;

/* Render bookkeeping (render work only): the generation + LED count the last
 * pushed frame was built from, and whether that frame animates with time. A
 * static frame (per-key map, solid, gradient, off) is pushed once per change
 * instead of every period — on an I2C LED controller that is a bus transaction
 * per LED per frame. */
static uint32_t rgb_pushed_gen;
static uint32_t rgb_pushed_ms;
static uint16_t rgb_pushed_count;
static bool     rgb_pushed_valid;
static bool     rgb_pushed_animates;

/* Re-probe interval for a declared-but-not-ready LED device: starts at the frame
 * period and doubles up to CONFIG_REMAPPR_RGB_LED_REPROBE_MAX_MS. */
static uint32_t rgb_reprobe_ms;

static bool rgb_effect_animates(uint8_t effect)
{
	return effect == REMAPPR_RGB_BREATHING || effect == REMAPPR_RGB_RAINBOW ||
	       effect == REMAPPR_RGB_CYCLE;
}

/* Something that can alter the frame changed: render now. The loop parks on a
 * static frame, so every setter that bumps rgb_gen calls this. Any context. */
static void rgb_kick(void)
{
	if (rgb_inited && !rgb_no_device) {
		(void)k_work_reschedule(&rgb_dwork, K_NO_WAIT);
	}
}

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
		rgb_gen++;
		/* RGB_SYNC is whole-device (§7 carries one state), so a synced
		 * effect drives every zone. A later per-target set overrides just
		 * that zone. */
		for (size_t i = 0; i < RGB_ZONE_TARGETS; i++) {
			rgb_zone_state[i] = *s;
			rgb_zone_have[i] = true;
		}
	}
	rgb_kick();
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

/* Green above 50 %, amber above 20 %, red below. */
static struct remappr_rgb rgb_gauge_color(uint8_t pct)
{
	if (pct > 50U) {
		return (struct remappr_rgb){.r = 0, .g = 160, .b = 0};
	}
	if (pct > 20U) {
		return (struct remappr_rgb){.r = 160, .g = 90, .b = 0};
	}
	return (struct remappr_rgb){.r = 160, .g = 0, .b = 0};
}

/* The gauge, while one is shown: @return true when it filled rgb_pixels. */
static bool rgb_render_gauge(void)
{
	uint8_t pct = 0U;
	bool on;

	K_SPINLOCK(&rgb_lock) {
		rgb_gauge_on = rgb_gauge_on &&
			       (int32_t)(rgb_gauge_until - k_uptime_get_32()) > 0;
		on = rgb_gauge_on;
		pct = rgb_gauge_pct;
	}
	if (!on) {
		return false;
	}

	const struct remappr_rgb color = rgb_gauge_color(pct);
	/* At least one LED: an empty battery still shows as one red LED. */
	uint16_t lit = (uint16_t)MAX(((uint32_t)rgb_count * pct + 99U) / 100U, 1U);

	for (uint16_t i = 0; i < rgb_count; i++) {
		rgb_pixels[i] = (i < lit) ? color : (struct remappr_rgb){0, 0, 0};
	}
	return true;
}

/* Render one frame into rgb_pixels. @return true if there is something to push;
 * *animates reports whether the frame changes with time alone. */
static bool rgb_render_frame(bool *animates)
{
	struct remappr_rgb_sync s;
	uint8_t layer, master;
	bool have;

	*animates = false;

	if (rgb_render_gauge()) {
		*animates = true; /* so the frame after it ends is pushed */
		return true;
	}

	/* Per-key: each LED renders its authored color (1:1 LED index = key
	 * position) for the active layer. The mutex keeps the map's owner from
	 * rewriting it mid-pass (see rgb_km_mutex). */
	k_mutex_lock(&rgb_km_mutex, K_FOREVER);
	if (rgb_keymap != NULL && rgb_keymap->colors != NULL) {
		K_SPINLOCK(&rgb_lock) {
			layer = rgb_layer;
			master = rgb_master;
		}
		for (uint16_t i = 0; i < rgb_count; i++) {
			rgb_pixels[i] = remappr_rgb_keymap_render(rgb_keymap, layer, i,
								  master);
		}
		k_mutex_unlock(&rgb_km_mutex);
		return true;
	}
	k_mutex_unlock(&rgb_km_mutex);

	if (RGB_HAVE_ZONES) {
		/* Zoned board: each target renders its own state into its own
		 * slice, phased against the same clock. A zone with no state stays
		 * dark rather than borrowing another's. */
		uint32_t now = rgb_now_ms();
		bool any = false;

		memset(rgb_pixels, 0, sizeof(rgb_pixels[0]) * rgb_count);

		for (size_t z = 0; z < ARRAY_SIZE(rgb_zones); z++) {
			const struct rgb_zone *zone = &rgb_zones[z];
			struct remappr_rgb_sync zs;
			bool zhave;
			uint16_t off = zone->offset;
			uint16_t len = zone->length;

			if (off >= rgb_count) {
				continue; /* zone past the real strip */
			}
			if (len == 0U || (uint32_t)off + len > rgb_count) {
				len = (uint16_t)(rgb_count - off);
			}

			K_SPINLOCK(&rgb_lock) {
				zs = rgb_zone_state[zone->target];
				zhave = rgb_zone_have[zone->target];
			}
			if (!zhave) {
				continue;
			}
			/* Rendered with the ZONE's length, so a gradient or rainbow
			 * spreads across the zone, not the chain. */
			for (uint16_t i = 0; i < len; i++) {
				rgb_pixels[off + i] = remappr_rgb_render(&zs, i, len, now);
			}
			*animates = *animates || rgb_effect_animates(zs.effect);
			any = true;
		}
		return any;
	}

	K_SPINLOCK(&rgb_lock) {
		s = rgb_state;
		have = rgb_have;
	}
	if (!have) {
		return false;
	}

	uint32_t now = rgb_now_ms();

	for (uint16_t i = 0; i < rgb_count; i++) {
		rgb_pixels[i] = remappr_rgb_render(&s, i, rgb_count, now);
	}
	*animates = rgb_effect_animates(s.effect);
	return true;
}

/* Scale the rendered frame to @p pct of its brightness (100 = as rendered). */
static void rgb_scale_frame(uint8_t pct)
{
	if (pct >= 100U) {
		return;
	}
	for (uint16_t i = 0; i < rgb_count; i++) {
		rgb_pixels[i].r = (uint8_t)((rgb_pixels[i].r * pct) / 100U);
		rgb_pixels[i].g = (uint8_t)((rgb_pixels[i].g * pct) / 100U);
		rgb_pixels[i].b = (uint8_t)((rgb_pixels[i].b * pct) / 100U);
	}
}

/* Output held dark: push one black frame (when there is a device) and park the
 * loop; remappr_rgb_led_set_output_pct() restarts it. */
static void rgb_push_dark(void)
{
	if (rgb_count > 0U) {
		memset(rgb_pixels, 0, sizeof(rgb_pixels[0]) * rgb_count);
		(void)rgb_be->update(rgb_pixels, rgb_count);
	}
	rgb_pushed_valid = false;
}

/* When the loop runs next: every frame while the frame animates; for a static
 * frame only to re-push it at CONFIG_REMAPPR_RGB_LED_STATIC_REFRESH_MS (or
 * never), since the setters kick the loop on a change. Nothing shown: parked.
 * k_work_schedule, so a kick queued meanwhile is not pushed back. */
static void rgb_schedule_next(uint32_t now_ms)
{
	const uint32_t refresh = CONFIG_REMAPPR_RGB_LED_STATIC_REFRESH_MS;

	if (!rgb_pushed_valid) {
		return;
	}
	if (rgb_pushed_animates) {
		(void)k_work_schedule(&rgb_dwork, K_MSEC(CONFIG_REMAPPR_RGB_LED_FRAME_MS));
		return;
	}
	if (refresh == 0U) {
		return;
	}

	const uint32_t age = now_ms - rgb_pushed_ms;

	(void)k_work_schedule(&rgb_dwork, K_MSEC((age < refresh) ? refresh - age : 0U));
}

static void rgb_render_work(struct k_work *w)
{
	uint32_t gen;
	uint8_t pct;
	bool animates;

	ARG_UNUSED(w);

	K_SPINLOCK(&rgb_lock) {
		pct = rgb_output_pct;
	}
	if (pct == 0U) {
		rgb_push_dark();
		return;
	}

	/* The led-strip device can finish init AFTER the first probe (e.g. the
	 * module manager runs remappr_rgb_led_init() before the POST_KERNEL strip
	 * driver is ready). Re-probe until it's ready so the strip comes alive
	 * without depending on a fixed init order — backing off, so a device that
	 * never comes up does not cost a wakeup every frame. */
	if (rgb_count == 0U) {
		int n = rgb_be->probe();

		if (n == -ENOTSUP) {
			rgb_no_device = true; /* nothing declared after all: state-only */
			return;
		}
		if (n <= 0) {
			rgb_reprobe_ms = MIN(rgb_reprobe_ms * 2U,
					     (uint32_t)CONFIG_REMAPPR_RGB_LED_REPROBE_MAX_MS);
			k_work_reschedule(&rgb_dwork, K_MSEC(rgb_reprobe_ms));
			return;
		}
		rgb_count = (n < CONFIG_REMAPPR_RGB_LED_MAX) ? (uint16_t)n
							     : CONFIG_REMAPPR_RGB_LED_MAX;
		LOG_INF("RGB backend %s ready (late), %u LEDs", rgb_be->name, rgb_count);
	}

	K_SPINLOCK(&rgb_lock) {
		gen = rgb_gen;
	}

	/* Nothing changed since a static frame went out: the device still shows
	 * it, so skip the render and the push — but re-push it now and then, so a
	 * strip that lost power (a switched ext-power rail) does not stay dark
	 * until the next state change. */
	uint32_t now_ms = k_uptime_get_32();

	if (rgb_pushed_valid && !rgb_pushed_animates && gen == rgb_pushed_gen &&
	    rgb_count == rgb_pushed_count &&
	    (CONFIG_REMAPPR_RGB_LED_STATIC_REFRESH_MS == 0 ||
	     (uint32_t)(now_ms - rgb_pushed_ms) < CONFIG_REMAPPR_RGB_LED_STATIC_REFRESH_MS)) {
		rgb_schedule_next(now_ms);
		return;
	}

	/* Nothing to show (no state yet): park until a setter gives some. */
	rgb_pushed_valid = false;
	if (rgb_render_frame(&animates)) {
		rgb_scale_frame(pct);
		(void)rgb_be->update(rgb_pixels, rgb_count);
		rgb_pushed_ms = now_ms;
		rgb_pushed_gen = gen;
		rgb_pushed_count = rgb_count;
		rgb_pushed_animates = animates;
		rgb_pushed_valid = true;
	}
	rgb_schedule_next(now_ms);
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
		n = remappr_node_bus_send_control(REMAPPR_PKT_RGB_SYNC,
						  REMAPPR_CTRL_BROADCAST, body,
						  REMAPPR_RGB_SYNC_LEN);
		if (n != 0) {
			/* send_control fails only before it floods or self-applies
			 * (bus not up yet, bad length) — so this node's own strip would
			 * stay dark. Latch locally; the cluster catches up on the next
			 * successful set. */
			rgb_latch(&local);
		}
		return n;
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
			rgb_gen++;
			/* Whole-device set drives every zone too (see rgb_latch). */
			for (size_t i = 0; i < RGB_ZONE_TARGETS; i++) {
				rgb_zone_state[i] = local;
				rgb_zone_have[i] = true;
			}
		}
		rgb_kick();
		return 0;
	}
#endif
}

int remappr_rgb_led_set_target(uint8_t target, const struct remappr_rgb_sync *s)
{
	if (s == NULL || s->effect >= REMAPPR_RGB_EFFECT_COUNT) {
		return -EINVAL;
	}
	if (target >= RGB_ZONE_TARGETS) {
		return -EINVAL;
	}
	if (RGB_HAVE_ZONES && rgb_zone_of(target) == NULL) {
		return -ENODEV; /* this board wires no LEDs for that role */
	}
	if (!RGB_HAVE_ZONES) {
		/* No zones: every target IS the whole device, so this is the
		 * ordinary whole-device set (and still floods, as before). */
		return remappr_rgb_led_set(s);
	}

	/* Zone-local: nothing is flooded — which LEDs serve which role is a
	 * property of THIS board's wiring, not of the cluster effect. Preserve a
	 * running effect's epoch across parameter nudges, same rule as the
	 * whole-device path, so a brightness step does not restart the animation. */
	{
		struct remappr_rgb_sync local = *s;

		K_SPINLOCK(&rgb_lock) {
			if (rgb_zone_have[target] &&
			    rgb_zone_state[target].effect == local.effect) {
				local.epoch_ms = rgb_zone_state[target].epoch_ms;
			} else {
				local.epoch_ms = rgb_now_ms();
			}
			rgb_zone_state[target] = local;
			rgb_zone_have[target] = true;
			rgb_gen++;
		}
	}
	rgb_kick();
	return 0;
}

bool remappr_rgb_led_current_target(uint8_t target, struct remappr_rgb_sync *out)
{
	bool have;

	if (target >= RGB_ZONE_TARGETS) {
		return false;
	}
	if (!RGB_HAVE_ZONES) {
		return remappr_rgb_led_current(out);
	}
	if (rgb_zone_of(target) == NULL) {
		return false;
	}

	K_SPINLOCK(&rgb_lock) {
		have = rgb_zone_have[target];
		if (have && out != NULL) {
			*out = rgb_zone_state[target];
		}
	}
	return have;
}

bool remappr_rgb_led_zone_span(uint8_t target, uint16_t *offset, uint16_t *len)
{
	const struct rgb_zone *zone;

	if (target >= RGB_ZONE_TARGETS) {
		return false;
	}
	if (!RGB_HAVE_ZONES) {
		/* One implicit zone: the whole strip, for every target. */
		if (offset != NULL) {
			*offset = 0U;
		}
		if (len != NULL) {
			*len = rgb_count;
		}
		return true;
	}

	zone = rgb_zone_of(target);
	if (zone == NULL) {
		return false;
	}
	if (offset != NULL) {
		*offset = zone->offset;
	}
	if (len != NULL) {
		/* A 0-length zone runs to the end of the strip; report what that
		 * resolves to now (0 until the strip has been probed). */
		*len = (zone->length != 0U)
			       ? zone->length
			       : (uint16_t)((zone->offset < rgb_count)
						    ? (rgb_count - zone->offset)
						    : 0U);
	}
	return true;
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
	/* Blocks until an in-flight per-key pass is done with the old map. */
	k_mutex_lock(&rgb_km_mutex, K_FOREVER);
	rgb_keymap = km;
	K_SPINLOCK(&rgb_lock) {
		rgb_gen++;
	}
	k_mutex_unlock(&rgb_km_mutex);
	rgb_kick();
}

void remappr_rgb_led_set_layer(uint8_t layer)
{
	bool changed = false;

	K_SPINLOCK(&rgb_lock) {
		changed = (rgb_layer != layer);
		rgb_layer = layer;
		rgb_gen += changed ? 1U : 0U;
	}
	if (changed) {
		rgb_kick();
	}
}

void remappr_rgb_led_set_brightness(uint8_t val)
{
	bool changed = false;

	K_SPINLOCK(&rgb_lock) {
		changed = (rgb_master != val);
		rgb_master = val;
		rgb_gen += changed ? 1U : 0U;
	}
	if (changed) {
		rgb_kick();
	}
}

void remappr_rgb_led_show_level(uint8_t pct, uint32_t ms)
{
	K_SPINLOCK(&rgb_lock) {
		rgb_gauge_pct = MIN(pct, 100U);
		rgb_gauge_until = k_uptime_get_32() + ms;
		rgb_gauge_on = true;
		rgb_gen++;
	}
	rgb_kick();
}

void remappr_rgb_led_set_output_pct(uint8_t pct)
{
	bool changed = false;

	pct = MIN(pct, 100U);
	K_SPINLOCK(&rgb_lock) {
		if (rgb_output_pct != pct) {
			rgb_output_pct = pct;
			rgb_gen++;
			changed = true;
		}
	}
	/* Dark: push the black frame now. Lit again: the loop was parked, so
	 * restart it. Before init there is no loop yet; init starts it. */
	if (changed) {
		rgb_kick();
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
	k_work_init_delayable(&rgb_dwork, rgb_render_work);
	rgb_reprobe_ms = CONFIG_REMAPPR_RGB_LED_FRAME_MS;
	rgb_inited = true;

	int n = rgb_be->probe();

	if (n > 0) {
		rgb_count = (n < CONFIG_REMAPPR_RGB_LED_MAX)
				    ? (uint16_t)n
				    : CONFIG_REMAPPR_RGB_LED_MAX;
		LOG_INF("RGB backend %s, %u LEDs", rgb_be->name, rgb_count);
	} else if (n == -ENOTSUP) {
		/* No LED device declared at all: the service is state-only for good,
		 * so do not keep a render work waking the system every frame. */
		rgb_count = 0U;
		rgb_no_device = true;
		LOG_INF("RGB backend %s: no device declared — state-only",
			rgb_be->name);
		return 0;
	} else {
		rgb_count = 0U;
		LOG_INF("RGB backend %s not ready — re-probing (state-only until then)",
			rgb_be->name);
	}

	k_work_reschedule(&rgb_dwork, K_MSEC(CONFIG_REMAPPR_RGB_LED_FRAME_MS));
	return 0;
}

#if defined(CONFIG_REMAPPR_BATTERY_SVC)
/* The battery shown as a gauge on the LEDs. */
static void rgb_led_battery_show(const struct remappr_battery_reading *r, bool low, uint32_t ms)
{
	ARG_UNUSED(low);
	if (r->soc_percent <= 100U) {
		remappr_rgb_led_show_level(r->soc_percent, ms);
	}
}

REMAPPR_BATTERY_LISTENER_DEFINE(rgb_led_battery, .show = rgb_led_battery_show);
#endif
