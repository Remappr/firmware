// pattern-check: skip — service API declarations only.
/*
 * A cluster's coordinator (subsys/remappr/cluster, docs/plans/universal-device-model.md
 * §9.1): what its members send, merged with what the node itself reports, on the
 * node's active host link. CONFIG_REMAPPR_CLUSTER_COORD.
 *
 * Every image that can be the coordinator can be a follower too, chosen at run time,
 * so the node reports through these calls in either role.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_COORD_H_
#define REMAPPR_CLUSTER_COORD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <remappr/node_bus.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_input_event;
struct remappr_kbd_state;
struct remappr_cluster_side_range; /* <remappr/config_blob.h> */

/** Take the members' input from the node bus. Call once the bus is up. */
void remappr_coord_start(void);

/** A follower that forwards its input itself, not through the host-link arbiter: a
 *  build without the cluster uplink. */
static inline bool remappr_coord_forwards(void)
{
	return !IS_ENABLED(CONFIG_REMAPPR_CLUSTER_UPLINK) && !remappr_node_bus_is_main();
}

/* ---- What this node itself reports, from the run loop -------------------- */

/** The settled keyboard report: with every member's keys to the host link, or
 *  upstream on a follower. */
void remappr_coord_kbd(const struct remappr_kbd_state *own);

/** The Consumer or System Control usage it holds, 0 on release. The last press of any
 *  source owns the channel, and only that source's release clears it. */
void remappr_coord_consumer(uint16_t usage);
void remappr_coord_sysctrl(uint16_t usage);

#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
/* ---- The run loop's part of the members' pointers ------------------------ */

/** A pointer edge the image queued (remappr_coord_post()). */
void remappr_coord_run(int32_t edge);

/** Every pass: hand on the motion that has come in, and let go of the members'
 *  buttons after a role change. */
void remappr_coord_tick(void);

/* ---- Provided by the image, for the members' pointers --------------------- */

/** Queue @p edge for the run loop, which gives it to remappr_coord_run(). On the
 *  node-bus thread. */
void remappr_coord_post(int32_t edge);

/** What all members hold together, by REMAPPR_MOUSE_HELD_BIT(). Report the buttons with
 *  the node's own, and repeat the directions while they are held. */
void remappr_coord_held(uint16_t held);

/** What the members moved since the last call, possibly nothing: report it as is. */
void remappr_coord_motion(int32_t dx, int32_t dy, int32_t wheel, int32_t hwheel);
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_GAMEPAD)
/* ---- One gamepad out of this node's own and its members' (§9.2) ----------- *
 * All on the run loop. */

/** This node's own gamepad report, the 17 bytes of lib/joystick. It is kept, and goes
 *  out with the members' at the end of the pass; the host is retried here. */
void remappr_coord_gamepad(const uint8_t report[17]);

/** Every pass, after the node's own inputs: merge, and send what changed. */
void remappr_coord_gamepad_run(void);

/** @p wait, shortened to when the next pass is due. */
uint32_t remappr_coord_gamepad_wait_us(uint32_t wait);
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* ---- §N4c mode A: members that send raw positions --------------------------
 *
 * Their inputs, and this node's own, each have a place in one keymap of the whole
 * cluster. */

/** The config's part: its forwarding mode and cluster map (TBL_CLUSTER), checked
 *  against the keymap of @p num_positions just decoded. At boot and after a COMMIT, on
 *  the run loop. */
void remappr_coord_map_apply(const uint8_t *buf, size_t len, uint16_t num_positions);

/** No config: back to what a node boots with. */
void remappr_coord_map_clear(void);

/** §5.3: where THIS node's own inputs sit in the cluster keymap: its side's range
 *  while side numbering is on and the active keymap covers that range, else all zero
 *  (its own keymap, unshifted). On the run loop. */
void remappr_coord_own_range(struct remappr_cluster_side_range *out);

/** Raw inputs dropped so far: of a member with no place, and past what the member
 *  declared (GET_CLUSTER_DIAG). */
void remappr_coord_raw_drops(uint32_t *no_node, uint32_t *oob);

/* Provided by the image. */

/** This node's own inputs. rows x cols covers its positions, and may round up. */
struct remappr_coord_inputs {
	uint16_t positions;
	uint8_t rows;
	uint8_t cols;
	uint8_t encoders;
	uint8_t sliders;
};
void remappr_coord_own_inputs(struct remappr_coord_inputs *out);

/** A member's key edge, encoder detent or slider move at its place in the cluster, on
 *  the node-bus thread: queue it for the run loop. @p time_us is its capture time (µs
 *  of uptime, 0 = unknown). */
void remappr_coord_position(uint16_t pos, bool pressed, uint32_t time_us);
void remappr_coord_encoder(uint8_t index, bool clockwise, uint32_t time_us);
void remappr_coord_slider(uint8_t index, uint8_t to, uint32_t time_us);
#endif

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_COORD_H_ */
