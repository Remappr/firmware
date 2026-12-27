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
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <remappr/node_bus.h>

#ifdef __cplusplus
extern "C" {
#endif

struct remappr_input_event;
struct remappr_kbd_state;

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

/** A member's edge of a pointer binding: a held move or scroll direction, which the
 *  image repeats. */
void remappr_coord_pointer_action(uint8_t op, uint8_t code, bool pressed);

/** The buttons all members hold together: report them with the node's own. */
void remappr_coord_buttons(uint8_t held);

/** What the members moved since the last call, possibly nothing: report it as is. */
void remappr_coord_motion(int32_t dx, int32_t dy, int32_t wheel, int32_t hwheel);
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/** Provided by the image. §N4c mode A: take a key, encoder or slider event of a
 *  member that sends raw positions. On the node-bus thread. @return false when the
 *  member resolves its own input (mode B). */
bool remappr_coord_raw_input(const struct remappr_input_event *ev);
#endif

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_COORD_H_ */
