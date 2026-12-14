/*
 * Peer cluster link, transport-neutral (docs/plans/universal-device-model.md §8.4,
 * §8.5): the one pairing entry the PEER_PAIR verb, &peerpair and a bound
 * button reach. The ESB peer (subsys/remappr/cluster/peer_esb) or the BLE peer
 * (subsys/remappr/cluster/peer_ble) implements it; an image builds one.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PEER_H_
#define REMAPPR_PEER_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Pair this half with its peer for @p seconds (0 ends it).
 * @return 0, -ENODEV when the peer link is not up yet (no radio role, or the
 * Bluetooth stack is not ready), or a negative errno.
 */
int remappr_peer_pair(uint8_t seconds);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PEER_H_ */
