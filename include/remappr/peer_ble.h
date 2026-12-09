/*
 * BLE peer link core (docs/universal-device-model.md §8.5, D6 BLE part 2).
 * Pure C, no Zephyr Bluetooth dependency: the decision core the BLE peer glue
 * (subsys/remappr/cluster/peer_ble) drives, unit-tested on native_sim.
 *
 * Events go in (pairing window, link up and down, election, host link) and a
 * plan comes out: what the peer advertiser and scanner run now, whether to
 * drop the link, and whether the recorded role changed and must be stored.
 *
 * - Pairing window: advertise pairable; a half with its own host link also
 *   scans (it connects, so it is the central). Two halves both on a host both
 *   scan; if two links form, the one whose central has the lower address stays.
 * - Bonded, unlinked: the recorded role of the last link goes first (central
 *   scans, peripheral advertises) and the two alternate every yield period, so
 *   two halves that both recorded one role still meet.
 * - Linked: the coordinator must be the central; a mismatch that holds for the
 *   settle time drops the link and records the reversed role.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_PEER_BLE_H_
#define REMAPPR_PEER_BLE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum remappr_pble_role {
	REMAPPR_PBLE_NONE = 0,
	REMAPPR_PBLE_CENTRAL = 1,
	REMAPPR_PBLE_PERIPHERAL = 2,
};

enum remappr_pble_adv {
	REMAPPR_PBLE_ADV_OFF = 0,
	REMAPPR_PBLE_ADV_PAIRABLE = 1, /* peer UUID + cluster id, any central */
	REMAPPR_PBLE_ADV_BONDED = 2,   /* for the bonded coordinator only */
};

enum remappr_pble_scan {
	REMAPPR_PBLE_SCAN_OFF = 0,
	REMAPPR_PBLE_SCAN_PAIRING = 1,   /* continuous */
	REMAPPR_PBLE_SCAN_RECONNECT = 2, /* duty-cycled, for the bonded peer */
};

/** What the glue runs now (remappr_pble_tick()). */
struct remappr_pble_plan {
	uint8_t adv;    /**< enum remappr_pble_adv */
	uint8_t scan;   /**< enum remappr_pble_scan */
	bool drop_link; /**< disconnect the peer link (role swap or re-pairing) */
	bool store;     /**< last_role changed: persist it */
};

/** One advert the scanner saw, as the glue parsed it. */
struct remappr_pble_advert {
	bool peer_uuid;      /**< carries the peer service UUID */
	bool bonded_addr;    /**< from the bonded peer's identity address */
	uint64_t cluster_id; /**< from the service data, 0 if none */
};

struct remappr_pble {
	uint32_t yield_ms;
	uint32_t settle_ms;
	uint32_t pair_end;
	uint32_t unlinked_since;
	uint32_t mismatch_since;
	uint64_t cluster_id; /**< this half's (§5.1) */
	bool pairing;
	bool mismatch;
	bool bonded;
	bool host;   /**< this half has its own host link */
	bool coord;  /**< this half is the elected coordinator */
	bool linked;
	uint8_t link_role; /**< enum remappr_pble_role of the link up now */
	uint8_t last_role; /**< enum remappr_pble_role of the last link, stored */
};

/** Start unlinked, unbonded, no window. */
void remappr_pble_init(struct remappr_pble *p, uint32_t yield_ms, uint32_t settle_ms,
		       uint32_t now);

/** The stored state at boot: is there a peer bond, and the last link's role. */
void remappr_pble_restore(struct remappr_pble *p, bool bonded, uint8_t last_role);

void remappr_pble_set_host(struct remappr_pble *p, bool host);
void remappr_pble_set_coord(struct remappr_pble *p, bool coord);
void remappr_pble_set_cluster_id(struct remappr_pble *p, uint64_t id);

/** Open the pairing window for @p seconds; 0 closes it. A linked half drops
 *  its link to pair again (the next tick says so). */
void remappr_pble_pair(struct remappr_pble *p, uint8_t seconds, uint32_t now);

/** The peer link came up in @p role (enum remappr_pble_role), with a bond. */
void remappr_pble_link_up(struct remappr_pble *p, uint8_t role, uint32_t now);
void remappr_pble_link_down(struct remappr_pble *p, uint32_t now);

/** Forget the peer (the bond is gone). */
void remappr_pble_unbonded(struct remappr_pble *p);

/** The plan for @p now; also ends an expired window and decides a swap. */
struct remappr_pble_plan remappr_pble_tick(struct remappr_pble *p, uint32_t now);

/** Should an incoming connection be kept (the peripheral's filter)? */
bool remappr_pble_accept(const struct remappr_pble *p, bool from_bonded_peer, uint32_t now);

/** Should the scanner connect to this advert (the central's filter)? */
bool remappr_pble_scan_match(const struct remappr_pble *p, const struct remappr_pble_advert *a,
			     uint32_t now);

/** Service data in the peer advert: the 128-bit peer service UUID, then the
 *  sender's 64-bit cluster id, little-endian (§8.5). */
#define REMAPPR_PBLE_SVC_DATA_LEN 24U

/** Fill @p out with the service data for @p uuid (16 B, little-endian as on
 *  air) and @p cluster_id. */
void remappr_pble_svc_data(uint8_t out[REMAPPR_PBLE_SVC_DATA_LEN], const uint8_t uuid[16],
			   uint64_t cluster_id);

/** Read one 128-bit service data field: true when it is the peer service's
 *  (@p uuid), with the sender's cluster id in @p cluster_id. */
bool remappr_pble_svc_data_parse(const uint8_t *data, uint8_t len, const uint8_t uuid[16],
				 uint64_t *cluster_id);

/**
 * Two peer links at once (both halves scanned in the window): keep the one
 * whose central has the lower address. Addresses are 6 B, little-endian.
 * Returns 0 to keep link a, 1 to keep link b.
 */
int remappr_pble_dup_keep(const uint8_t central_a[6], const uint8_t central_b[6]);

/* ---- the glue (subsys/remappr/cluster/peer_ble), BLE peer images only ---- */

/** Start the BLE peer link once the Bluetooth stack is up and its settings
 *  (bonds, the recorded role) are loaded. ble.c calls it at the end of its
 *  init; an image without a BLE host link starts it at boot itself. */
void remappr_peer_ble_start(void);

/** The election as the ble-peer port sees it (node_bus_ble.c): once
 *  @p settled, the coordinator must be the link's central (§8.5). */
void remappr_peer_ble_election(bool settled, bool coordinator);

/** Received node-bus stream bytes, on the Bluetooth RX thread. */
typedef void (*remappr_peer_ble_rx_fn)(const uint8_t *data, size_t len);
void remappr_peer_ble_set_rx(remappr_peer_ble_rx_fn fn);

/** The link is up, encrypted, and the pipe open both ways. */
bool remappr_peer_ble_ready(void);

/** The largest chunk the BLE peer image asks for: ATT MTU 247 − 3. */
#define REMAPPR_PEER_BLE_CHUNK_BUF 244U

/** The largest chunk one send carries (ATT MTU − 3), 0 without a link. */
size_t remappr_peer_ble_chunk_max(void);

/** Send one chunk of the stream (a notify or a write without response). */
int remappr_peer_ble_send(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PEER_BLE_H_ */
