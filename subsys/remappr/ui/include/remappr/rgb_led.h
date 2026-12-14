/*
 * Remappr RGB LED service (architecture plan §7, M10b) — the node-bus glue that
 * carries the pure lib/ui/feedback/rgb engine (lib/ui/include/remappr/rgb.h) onto a real LED strip.
 *
 * Cluster-wide RGB is synced by STATE, not pixels (§7): the main calls
 * remappr_rgb_led_set() once and the node_bus downstream CONTROL plane floods a
 * single RGB_SYNC frame to every node; each node decodes it, then renders the
 * effect locally and in phase against the §9 cluster clock. This service owns:
 *
 *   - the RGB_SYNC control-verb sink (decode + latch the cluster state),
 *   - the main-side sender (stamp the epoch, flood RGB_SYNC),
 *   - the periodic render loop that drives the chosen `remappr,led-strip` device
 *     from the pure renderer.
 *
 * On a board with no LED strip (native_sim / a stripless node) the state machine
 * still runs and latches the synced state; only the hardware push is skipped, so
 * the path stays unit-testable.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RGB_LED_H_
#define REMAPPR_RGB_LED_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/rgb.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Output backend: a thin adapter over one LED driver family so the render loop
 * drives addressable strips (led-strip API) OR RGB controller ICs (led API)
 * uniformly. Exactly one backend is compiled in (the REMAPPR_RGB_LED_BACKEND
 * Kconfig choice) and provides this via remappr_rgb_backend().
 */
struct remappr_rgb_backend {
	const char *name;
	/** Bind the chosen device; return the LED count (>0), -ENOTSUP when no
	 *  device is declared at all (the service then stays state-only and
	 *  never re-probes), or another negative errno while a declared device
	 *  is not ready yet (re-probed with back-off). */
	int (*probe)(void);
	/** Push @p count rendered pixels to the device. @return 0 or -errno. */
	int (*update)(const struct remappr_rgb *px, uint16_t count);
};

/** The compiled-in output backend (never NULL). */
const struct remappr_rgb_backend *remappr_rgb_backend(void);

/**
 * Bind the output backend and start the periodic render loop. When
 * REMAPPR_RGB_LED_SYNC is enabled this also registers the node-bus RGB_SYNC
 * sink (requires remappr_node_bus_init() first). Idempotent.
 * @return 0 or a negative errno.
 */
int remappr_rgb_led_init(void);

/**
 * Set the cluster RGB effect state. With REMAPPR_RGB_LED_SYNC it is stamped with
 * the §9 cluster clock and flooded as an RGB_SYNC verb so every node phases
 * alike; standalone it just drives this node's render loop. @return 0, -EINVAL
 * on a NULL/bad effect, or a negative node_proto error from the flood.
 */
int remappr_rgb_led_set(const struct remappr_rgb_sync *s);

/**
 * Copy the currently-latched effect state into @p out. @return true if a state
 * has been set or received since init, false if none yet.
 */
bool remappr_rgb_led_current(struct remappr_rgb_sync *out);

/* ---- per-key static map (§7 per-key RGB, M12.5) -------------------------- */

/**
 * Install the per-key static color map (decoded from the config blob's
 * TBL_RGB). While a map is set the render loop paints per-key colors for the
 * active layer instead of the effect. @p km must outlive the call; pass NULL to
 * clear it and fall back to effect rendering.
 *
 * The render loop reads the map's contents on its own thread. This call does
 * not return while a frame is still reading the PREVIOUS map, so to rewrite a
 * map in place: set_keymap(NULL), rewrite, set_keymap(map). May block briefly;
 * not callable from an ISR.
 */
void remappr_rgb_led_set_keymap(const struct remappr_rgb_keymap *km);

/** Select the active layer whose per-key colors are shown (default 0). */
void remappr_rgb_led_set_layer(uint8_t layer);

/** Master brightness 0..255 for per-key colors (255 = as authored, default). */
void remappr_rgb_led_set_brightness(uint8_t val);

/**
 * How bright the LEDs may be, 0..100 % of what they would show (the device
 * power level through the RGB part's "In sleep" setting; default 100). 0
 * pushes one dark frame and parks the render loop until it is raised again,
 * so a sleeping device has no render wakeups.
 */
void remappr_rgb_led_set_output_pct(uint8_t pct);

/**
 * Show a level gauge over whatever the LEDs show, for @p ms: the first
 * @p pct % of the LEDs lit, green above 50 %, amber above 20 %, red below
 * (the battery charge). The LEDs go back to their effect after.
 */
void remappr_rgb_led_show_level(uint8_t pct, uint32_t ms);

/* ---- lighting zones (§5.2-G lighting targets) ----------------------------
 *
 * A board may split the bound strip into zones, one per lighting TARGET
 * (`remappr,led-zone` devicetree nodes), so &backlight and &underglow drive
 * different LEDs of the same chain instead of fighting over all of them.
 *
 * With NO zones declared — the normal case — the whole strip is one implicit
 * zone that every target drives, which is exactly the pre-zone behavior.
 *
 * Cluster sync is unchanged and remains WHOLE-DEVICE: an RGB_SYNC frame carries
 * one state (§7 wire), so a received sync latches every zone. Per-zone cluster
 * sync would be a wire change.
 */

/**
 * Set the effect state for one lighting target (enum remappr_light_target).
 * Local only — nothing is flooded, because the target is a property of THIS
 * board's wiring.
 * @return 0, -EINVAL on a NULL/bad effect, or -ENODEV when this board declares
 * no zone for @p target (the action is then dropped rather than leaking onto
 * another role's LEDs).
 */
int remappr_rgb_led_set_target(uint8_t target, const struct remappr_rgb_sync *s);

/**
 * Copy the effect state currently latched for @p target into @p out.
 * @return true when that target has a state (and a zone), false otherwise.
 */
bool remappr_rgb_led_current_target(uint8_t target, struct remappr_rgb_sync *out);

/**
 * Report the strip slice serving @p target: @p offset / @p len (either may be
 * NULL). @return true when the target has a zone. With no zones declared every
 * target reports the whole strip.
 */
bool remappr_rgb_led_zone_span(uint8_t target, uint16_t *offset, uint16_t *len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RGB_LED_H_ */
