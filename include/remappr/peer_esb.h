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
 * Pair this half with its peer for @p seconds (0 ends it): as the hub role,
 * open the mini-hub's pairing window; as the device role, forget the stored
 * bond if any and arm pairing, disarmed again after @p seconds unless bonded.
 * @return 0, -ENODEV when the radio has no role, or a negative errno from
 * queueing the request.
 */
int remappr_peer_esb_pair(uint8_t seconds);

/** A member's input the mini-hub decoded: the REMAPPR_HUB_ACT_* input bits of
 *  @p actions say which fields of @p out are fresh. Runs on the mini-hub
 *  thread. */
typedef void (*remappr_peer_hub_input_cb)(int actions, const struct remappr_hub_out *out);

/** A CTRL payload a member sent (decrypted, <= REMAPPR_RADIO_CTRL_MAX bytes).
 *  Runs on the mini-hub thread. */
typedef void (*remappr_peer_hub_ctrl_cb)(const uint8_t *frame, size_t len);

/** Where decoded input and CTRL go; NULL drops them. */
void remappr_peer_hub_set_cbs(remappr_peer_hub_input_cb input, remappr_peer_hub_ctrl_cb ctrl);

/** Start the mini-hub (the radio must be the hub role's). No-op if running. */
void remappr_peer_hub_start(void);

/** Stop it and wait for its loop to let go of the radio.
 *  @return 0, or -ETIMEDOUT. */
int remappr_peer_hub_stop(void);

/** Open the pairing window for @p ms (0 closes it). Taken by the mini-hub
 *  thread at its next pass. @return 0, or -EAGAIN if its queue is full. */
int remappr_peer_hub_pair(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PEER_ESB_H_ */
