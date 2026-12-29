// pattern-check: skip — service API declarations only.
/*
 * A cluster member's forward path (subsys/remappr/cluster, docs/plans/universal-device-model.md
 * §9.1): a follower's function reports go upstream to its coordinator as node-bus
 * input events, and the cluster uplink is the host-link arbiter's sink for them.
 *
 * The forwarder diffs each report against what the coordinator was sent and
 * commits an edge only once the bus accepted it; a refused edge is retried from
 * the run loop (remappr_cluster_fwd_retry). Every call is on the run-loop
 * thread, except remappr_cluster_fwd_reset (any thread).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_FWD_H_
#define REMAPPR_CLUSTER_FWD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_kbd_state;

/* ---- Forwarder (CONFIG_REMAPPR_CLUSTER_FWD) ---- */

/** Forward the settled keyboard report: each changed usage and modifier as an
 *  INPUT_KEY edge (the resolved HID usage in input_id, mode B). */
void remappr_cluster_fwd_kbd(const struct remappr_kbd_state *state);

/** Forward the full-state Consumer usage (0 = release). */
void remappr_cluster_fwd_consumer(uint16_t usage);

/** Forward the full-state GD System Control usage (0 = release). */
void remappr_cluster_fwd_sysctrl(uint16_t usage);

/** Keep the Consumer / System Control forward value current while this node
 *  drives its own link (no cluster uplink), so a demotion re-emits only what
 *  is still held. */
void remappr_cluster_fwd_track_consumer(uint16_t usage);
void remappr_cluster_fwd_track_sysctrl(uint16_t usage);

/** Forward one §F pointer-action edge: input_id = (@p op << 8) | @p code. A
 *  refused edge is not retried (an edge carries no state to resync from). */
void remappr_cluster_fwd_pointer(uint8_t op, uint8_t code, bool pressed);

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_MOUSE)
struct remappr_radio_mouse;

/** Forward one pointer report (D5, §9.2): each changed button as a POINTER
 *  edge (op REMAPPR_MOUSE_KEY), its motion and scroll added to the carried sums
 *  that leave as at most one MOTION and one SCROLL record per pass. What is
 *  left goes out from remappr_cluster_fwd_retry(), which keeps
 *  remappr_cluster_fwd_pending() true until it is gone. From a keyboard with a
 *  pointer nothing is sent, or kept but the buttons held, while the coordinator
 *  does not advertise cap 13 (MOTION). */
void remappr_cluster_fwd_mouse(const struct remappr_radio_mouse *report);
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_GAMEPAD)
/** Forward the whole state of this node's gamepad (§9.2), REMAPPR_JOY_REPORT_LEN
 *  bytes. The newest one is kept: remappr_cluster_fwd_retry() hands it over again
 *  after a rejoin, or once the coordinator has a gamepad to show it on. */
void remappr_cluster_fwd_gamepad(const uint8_t *report);
#endif

/** Submit one forward edge captured @p age_us ago (0 = now). The sequence
 *  number advances only for an accepted edge. @return true when accepted. */
bool remappr_cluster_fwd_submit(uint8_t kind, uint16_t input_id, bool pressed,
				uint32_t age_us);

/** Re-send every edge the bus refused, and (a mouse member) the next MOTION /
 *  SCROLL record of what is still summed, and a gamepad's state. A coordinator, or a follower alone
 *  (§5.4), sends nothing. Cheap when nothing is pending. */
void remappr_cluster_fwd_retry(void);

/** True while remappr_cluster_fwd_retry() has something to re-send, so the
 *  run loop keeps ticking. */
bool remappr_cluster_fwd_pending(void);

/** Drop the forward caches (a role or uplink change, §N5a): every held usage
 *  re-emits as a fresh press. Any thread; the run loop applies it. */
void remappr_cluster_fwd_reset(void);

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/** §N4c mode A: a raw position edge was refused; retry on the next pass. */
void remappr_cluster_fwd_mark_dirty(void);

/* Provided by the image that forwards raw positions (the keyboard): re-send
 * its refused raw edges in order, @return false when one is still refused; */
bool remappr_cluster_fwd_raw_retry(void);
/* and forget them (a reset, or mode A ended). */
void remappr_cluster_fwd_raw_clear(void);
#endif

/* ---- Cluster uplink (CONFIG_REMAPPR_CLUSTER_UPLINK, §5.4) ---- */

/** Register the uplink with the host-link arbiter, above every local link. */
void remappr_cluster_uplink_register(void);

/** True while coordinated: this follower types through its coordinator. */
bool remappr_cluster_uplink_active(void);

/** Run loop, every pass: advance the hysteresis. @return true when the state
 *  changed since the last poll, so the caller re-drives its report and the
 *  arbiter switches now. */
bool remappr_cluster_uplink_poll(void);

/** True while the link changed but the hysteresis has not followed yet: a run
 *  loop that sleeps until input keeps polling meanwhile, so the switch lands
 *  while it is idle instead of on its first report. The node bus wakes the run
 *  loop on each upstream join and loss. */
bool remappr_cluster_uplink_settling(void);

/** The config's cluster_mode (REMAPPR_CLUSTER_MODE_*), or decode it from the
 *  blob (malformed or unknown → AUTO). */
void remappr_cluster_uplink_set_mode(uint8_t cluster_mode);
void remappr_cluster_uplink_apply_config(const uint8_t *buf, size_t len);

/** §5.8 cluster_power (CONFIG_REMAPPR_CLUSTER_POWER), likewise. */
void remappr_cluster_uplink_set_power(uint8_t cluster_power);
void remappr_cluster_uplink_apply_power(const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_FWD_H_ */
