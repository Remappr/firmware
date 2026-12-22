/*
 * Remappr haptic service (architecture plan §7, M10d) — drives the pure
 * lib/ui/feedback/haptic envelope (lib/ui/include/remappr/haptic.h) onto a real
 * PWM actuator (LRA/ERM).
 *
 * With REMAPPR_HAPTIC_SVC_SYNC an event source (the main, or a local input) floods
 * a HAPTIC_TRIGGER verb over the §7 downstream CONTROL plane and every addressed
 * node latches it; without a node bus the device latches its own. A periodic work
 * item samples remappr_haptic_amplitude() onto the chosen `remappr,haptic` PWM
 * channel until the envelope finishes. Unlike RGB this is a brief local
 * actuation, timed against local uptime (no cluster-phase alignment needed).
 *
 * On a board with no haptic actuator (native_sim / a node without one) the
 * trigger is still latched and the envelope still evaluated, only the PWM push is
 * skipped — so the path stays unit-testable.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HAPTIC_SVC_H_
#define REMAPPR_HAPTIC_SVC_H_

#include <stdint.h>

#include <remappr/haptic.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register the HAPTIC_TRIGGER control sink (with REMAPPR_HAPTIC_SVC_SYNC, which
 * requires remappr_node_bus_init() to have run), bind the chosen actuator (if any)
 * and start the (idle) render loop.
 * Idempotent. @return 0 or a negative errno.
 */
int remappr_haptic_init(void);

/**
 * Fire a haptic effect cluster-wide: flood it as a HAPTIC_TRIGGER verb (§7) and
 * self-apply on this node. Without REMAPPR_HAPTIC_SVC_SYNC it plays on this device
 * only. @return 0, -EINVAL on a NULL/bad effect, a negative node_proto error from
 * the flood, or (no sync) -ENODEV before remappr_haptic_init().
 */
int remappr_haptic_fire(const struct remappr_haptic_trigger *t);

/**
 * Last amplitude (0..255) sampled by the render loop — diagnostic / test hook.
 * 0 when idle.
 */
uint8_t remappr_haptic_current_amplitude(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HAPTIC_SVC_H_ */
