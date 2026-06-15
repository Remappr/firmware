/*
 * Remappr RGB LED service (architecture plan §7, M10b) — the node-bus glue that
 * carries the pure lib/rgb engine (include/remappr/rgb.h) onto a real LED strip.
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
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_RGB_LED_H_
#define REMAPPR_RGB_LED_H_

#include <stdbool.h>

#include <remappr/rgb.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register the RGB_SYNC control sink, bind the chosen LED strip (if any) and
 * start the periodic render loop. Requires remappr_node_bus_init() to have run.
 * Idempotent. @return 0 or a negative errno.
 */
int remappr_rgb_led_init(void);

/**
 * Main-side: set the cluster RGB state and flood it as an RGB_SYNC verb (§7).
 * @p s->epoch_ms is overwritten with the current cluster clock so every node
 * phases the effect against the same origin. @return 0, -EINVAL on a NULL/bad
 * effect, or a negative node_proto error from the flood.
 */
int remappr_rgb_led_set(const struct remappr_rgb_sync *s);

/**
 * Copy the currently-latched cluster RGB state into @p out. @return true if a
 * state has been set or received since init, false if none yet.
 */
bool remappr_rgb_led_current(struct remappr_rgb_sync *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RGB_LED_H_ */
