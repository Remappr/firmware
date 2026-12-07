// Pattern check: no GoF pattern (-) — rejected — thin glue around the existing hub library, two plain callbacks
/*
 * ESB peer cluster link (docs/universal-device-model.md §8.4, D6).
 *
 * Two single-chip nRF halves talk half to half over ESB, no dongle. The
 * coordinator runs a one-member mini-hub (lib/dongle_hub driven by
 * subsys/remappr/cluster/peer_esb/peer_hub.c); the follower runs the ordinary
 * device link (subsys/remappr/radio_link). One radio carries both roles, one at a
 * time (remappr_phy_set_role, radio_phy.h).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_PEER_ESB_H_
#define REMAPPR_PEER_ESB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/dongle_hub.h>
#include <remappr/node_proto_msg.h>
#include <remappr/radio_phy.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Give this half's radio to @p role: REMAPPR_PHY_ROLE_HUB parks the device link
 * and starts the mini-hub, REMAPPR_PHY_ROLE_DEV stops the mini-hub and brings
 * the device link back, REMAPPR_PHY_ROLE_NONE stops the mini-hub and leaves the
 * radio to nobody. The device role owns the radio from boot.
 * @return 0, or a negative errno from parking or resuming the device link.
 */
int remappr_peer_esb_set_role(enum remappr_phy_role role);

/**
 * Pair this half with its peer for @p seconds (0 ends it). A half that runs the
 * hub, or has a host link of its own, takes the hub role and opens the
 * mini-hub's pairing window (the esb-peer port turns the radio, see
 * remappr_peer_esb_pairing_hub()); any other half forgets its stored bond if
 * any and arms pairing as the device, disarmed again after @p seconds unless
 * bonded. @return 0, -ENODEV when the radio has no role, or a negative errno
 * from queueing the request.
 */
int remappr_peer_esb_pair(uint8_t seconds);

/** True while this half pairs as the hub (remappr_peer_esb_pair()): the
 *  esb-peer port keeps the radio in the hub role until the window ends. */
bool remappr_peer_esb_pairing_hub(void);

/** A member's input the mini-hub decoded: the REMAPPR_HUB_ACT_* input bits of
 *  @p actions say which fields of @p out are fresh. Runs on the mini-hub
 *  thread. */
typedef void (*remappr_peer_hub_input_cb)(int actions, const struct remappr_hub_out *out);

/** A CTRL payload a member sent (decrypted, <= REMAPPR_RADIO_CTRL_MAX bytes).
 *  Runs on the mini-hub thread. */
typedef void (*remappr_peer_hub_ctrl_cb)(const uint8_t *frame, size_t len);

/** Where decoded input goes; NULL drops it. */
void remappr_peer_hub_set_input_cb(remappr_peer_hub_input_cb cb);

/** Where member CTRL goes (the node-bus pipe, 0xE3); NULL drops it. */
void remappr_peer_hub_set_ctrl_cb(remappr_peer_hub_ctrl_cb cb);

/** Queue @p frame (< REMAPPR_RADIO_CTRL_MAX bytes: sealed, it must fit an ACK
 *  payload beside the container's flags) for the member: sealed and sent, in
 *  order, in the ACKs of its frames. @return 0, -ENODEV while the mini-hub is
 *  stopped, -EINVAL for a bad length, or -EAGAIN when full. */
int remappr_peer_hub_send_ctrl(const uint8_t *frame, size_t len);

/** True while the bonded member's session is up and it was heard within the
 *  roster horizon (1.5 s). */
bool remappr_peer_hub_linked(void);

/** remappr_peer_hub_linked(), and a frame arrived within @p us: a member
 *  sends every keepalive, so a short silence already means it left (the
 *  radio role turns on it; presence keeps the roster horizon). */
bool remappr_peer_hub_heard_within(uint32_t us);

/** Which side of the stored bond this half is. */
enum remappr_peer_bond_side {
	REMAPPR_PEER_BOND_NONE = 0, /* unbonded */
	REMAPPR_PEER_BOND_HUB,      /* paired as the hub */
	REMAPPR_PEER_BOND_MEMBER,   /* paired as the device (the bond's member id) */
};

/** This half's side of the stored bond. Reads settings: not for a hot path. */
enum remappr_peer_bond_side remappr_peer_bond_side(void);

/** True when the stored bond names this half as the member, i.e. it paired
 *  as the device. False unbonded. Reads settings: not for a hot path. */
bool remappr_peer_bond_is_member(void);

/** What an esb-peer port's radio role is decided from. @c hub_first is set
 *  while this half pairs as the hub, or holds the hub side of the bond and has
 *  not linked since boot. */
struct remappr_peer_esb_state {
	bool coordinator; /* the port faces members (the node is the main) */
	bool member;      /* the bond names this half as the member */
	bool hub_first;   /* run the hub while unlinked (see above) */
	bool linked;      /* the radio link is up */
	bool joined;      /* we joined our coordinator, or admitted our member */
	bool hub_at_loss; /* the radio ran the hub when the link last dropped */
};

/**
 * The radio role an esb-peer cluster port wants (docs/universal-device-model.md
 * §8.4). Unlinked, a half with @c hub_first runs the hub, so the bond's hub and
 * a pairing half are found before an election ran. Otherwise a follower runs
 * the device role, except that while linked it keeps its role until it joined
 * a coordinator (the election runs over this link). A coordinator runs the
 * hub, except one that paired as the member: linked, it keeps the role that
 * linked until its follower joined, then runs the hub (the follower turns to
 * the device at the same point); unlinked, it alternates every @p yield_ms,
 * from @p unlinked_ms = 0 starting with the role it ran when the link dropped
 * (the device from boot), so two halves that both won an election alone (both
 * on a host) still find each other, and a swapped pair relinks at once. Pure.
 */
static inline enum remappr_phy_role
remappr_peer_esb_want_role(const struct remappr_peer_esb_state *s, enum remappr_phy_role cur,
			   uint32_t unlinked_ms, uint32_t yield_ms)
{
	const bool linked = s->linked;
	const bool member = s->member;

	if (!linked && s->hub_first) {
		return REMAPPR_PHY_ROLE_HUB;
	}
	if (!s->coordinator) {
		if (linked && !s->joined && cur != REMAPPR_PHY_ROLE_NONE) {
			return cur;
		}
		return REMAPPR_PHY_ROLE_DEV;
	}
	if (!member) {
		return REMAPPR_PHY_ROLE_HUB;
	}
	if (linked && cur != REMAPPR_PHY_ROLE_NONE) {
		return s->joined ? REMAPPR_PHY_ROLE_HUB : cur;
	}
	const bool first_phase = (unlinked_ms / yield_ms) % 2U == 0U;

	return (first_phase == s->hub_at_loss) ? REMAPPR_PHY_ROLE_HUB : REMAPPR_PHY_ROLE_DEV;
}

/** Start the mini-hub (the radio must be the hub role's). No-op if running. */
void remappr_peer_hub_start(void);

/** Stop it and wait for its loop to let go of the radio.
 *  @return 0, or -ETIMEDOUT. */
int remappr_peer_hub_stop(void);

/** Open the pairing window for @p ms (0 closes it). Taken by the mini-hub
 *  thread at its next pass. @return 0, or -EAGAIN if its queue is full. */
int remappr_peer_hub_pair(uint32_t ms);

/* ---- member input into the merge (§8.4, D6 part 4) ---------------------- */

/** What the coordinator has taken from its member's input packets so far. */
struct remappr_peer_input {
	uint16_t member; /* the short id it belongs to; 0 = none */
	uint8_t  kbd[REMAPPR_HUB_KBD_LEN];
	uint8_t  buttons;
	uint16_t consumer;
	uint16_t system;
};

typedef void (*remappr_peer_input_emit_cb)(const struct remappr_input_event *ev, void *user);

/**
 * Diff one decoded input packet (@p actions = its REMAPPR_HUB_ACT_* input bits)
 * against @p st and @p emit the changes as node-bus input events from @p member,
 * stamped @p timestamp: KEY usages (modifiers as 0xE0..0xE7), CONSUMER and
 * SYSCTRL full-state usages, MOTION and SCROLL records, then POINTER button
 * edges. A different @p member starts from nothing; 0 emits nothing.
 */
void remappr_peer_input_diff(struct remappr_peer_input *st, uint16_t member, int actions,
			     const struct remappr_hub_out *out, uint16_t timestamp,
			     remappr_peer_input_emit_cb emit, void *user);

/** The node bus's 16 µs capture stamp for input @p age_us old at
 *  @p cluster_now_us (never 0, which means "no stamp"). */
uint16_t remappr_peer_input_stamp(uint32_t cluster_now_us, uint16_t age_us);

/** The mini-hub's input callback on the coordinator: the member's packets to
 *  the node-bus thread (remappr_node_bus_esb_input). */
void remappr_peer_input_rx(int actions, const struct remappr_hub_out *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PEER_ESB_H_ */
