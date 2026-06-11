/*
 * Remappr main/coordinator election (architecture plan §5/§6). Pure C, injected
 * wall clock, no allocation — the fuzzable decision core that the node_bus
 * subsystem and the cluster simulator both drive. Sits beside the node_proto
 * wire codec (one elected CLUSTER_MAIN per connected cluster).
 *
 * Two concerns live here:
 *   - the election SCORE and its lexicographic comparison (§6), plus the
 *     ELECTION_OFFER / BEACON payload (de)serializers (CONTROL payloads, §12);
 *   - the election FSM: epoch-numbered campaigns, T_elect timeout, the main's
 *     heartbeat, and failover when heartbeats stop (§6).
 *
 * Like the join FSM (node_proto.h), the FSM is pure: events + an injected
 * now_ms go in, an action bitmask comes out, and the glue performs the actions.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_NODE_ELECTION_H_
#define REMAPPR_NODE_ELECTION_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/node_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- node roles (§5) — a bitmask; a node may hold several ---------------- */
enum remappr_node_role {
	REMAPPR_ROLE_IDLE            = 0,
	REMAPPR_ROLE_STANDALONE_MAIN = 1u << 0,
	REMAPPR_ROLE_CLUSTER_MAIN    = 1u << 1,
	REMAPPR_ROLE_SATELLITE       = 1u << 2,
	REMAPPR_ROLE_ROUTER          = 1u << 3,
	REMAPPR_ROLE_USB_OUTPUT      = 1u << 4,
	REMAPPR_ROLE_RADIO_OUTPUT    = 1u << 5,
};

/* ---- transport class (§6, highest wins) ---------------------------------- */
enum remappr_transport_class {
	REMAPPR_XPORT_NONE   = 0,
	REMAPPR_XPORT_BLE    = 1,
	REMAPPR_XPORT_DONGLE = 2, /* 2.4 GHz */
	REMAPPR_XPORT_USB    = 3,
};

/* ==========================================================================
 * Election score (§6) — compared lexicographically:
 *   1. transport_class   (USB=3 > dongle=2 > BLE=1 > none=0)   higher wins
 *   2. config_priority   (user-set main_priority)              higher wins
 *   3. config_crc_valid  (holds a valid replicated config)     true wins
 *   4. inverted UID      (lowest hardware UID is the final tiebreak)
 * ========================================================================== */
struct remappr_election_score {
	uint8_t  transport_class; /* enum remappr_transport_class */
	uint8_t  config_priority;
	bool     config_crc_valid;
	uint8_t  uid_len;                       /* <= REMAPPR_HELLO_UID_MAX */
	uint8_t  uid[REMAPPR_HELLO_UID_MAX];    /* hardware unique id */
};

/**
 * Compare two scores. @return >0 if @p a is the stronger main candidate, <0 if
 * @p b is, 0 only if both scores (including UID) are identical.
 */
int remappr_election_score_cmp(const struct remappr_election_score *a,
			       const struct remappr_election_score *b);

/* ---- ELECTION_OFFER payload (CONTROL type REMAPPR_PKT_ELECTION_OFFER) ----- *
 * Wire layout (LE):
 *   0  u16 epoch
 *   2  u8  transport_class
 *   3  u8  config_priority
 *   4  u8  flags        (bit0 = config_crc_valid)
 *   5  u8  uid_len
 *   6  uid_len bytes
 */
#define REMAPPR_ELECTION_OFFER_WIRE_MIN 6

struct remappr_election_offer {
	uint16_t epoch;
	struct remappr_election_score score;
};

int remappr_election_offer_encode(const struct remappr_election_offer *o,
				  uint8_t *out, size_t out_cap);
int remappr_election_offer_decode(const uint8_t *in, size_t len,
				  struct remappr_election_offer *o);

/* ---- BEACON payload (CONTROL type REMAPPR_PKT_ROLE_ANNOUNCE) -------------- *
 * Flooded by the winning main to advertise the spanning tree (§4/§6).
 * Wire layout (LE): 0 u16 epoch, 2 u16 root (main node-id), 4 u8 depth.
 */
#define REMAPPR_BEACON_WIRE 5

struct remappr_beacon {
	uint16_t epoch;
	uint16_t root;  /* main's node-id */
	uint8_t  depth; /* hops from the root along the tree */
};

int remappr_beacon_encode(const struct remappr_beacon *b,
			  uint8_t *out, size_t out_cap);
int remappr_beacon_decode(const uint8_t *in, size_t len,
			  struct remappr_beacon *b);

/* ==========================================================================
 * Election FSM (§6)
 * ========================================================================== *
 *   IDLE --start--> CANDIDATE --(T_elect, still best)--> MAIN
 *                       |  \--(a better offer won)-----> SATELLITE
 *   MAIN --(higher-epoch beacon from another root)------> SATELLITE (+release host)
 *   SATELLITE --(heartbeats stop)----------------------> CANDIDATE (epoch+1)
 *
 * Higher epoch always wins; stale-epoch messages are discarded (§6).
 */

enum remappr_election_state {
	REMAPPR_ELECT_IDLE = 0,
	REMAPPR_ELECT_CANDIDATE, /* campaigning, T_elect running */
	REMAPPR_ELECT_MAIN,      /* won — CLUSTER_MAIN */
	REMAPPR_ELECT_SATELLITE, /* following a stronger main */
};

/** Actions the FSM asks the glue to perform (bitmask, ascending-bit order). */
enum remappr_election_action {
	REMAPPR_ELECT_ACT_NONE             = 0,
	REMAPPR_ELECT_ACT_BROADCAST_OFFER  = 1u << 0, /* send ELECTION_OFFER{epoch,score} */
	REMAPPR_ELECT_ACT_BECOME_MAIN      = 1u << 1, /* adopt CLUSTER_MAIN */
	REMAPPR_ELECT_ACT_FLOOD_BEACON     = 1u << 2, /* flood BEACON{epoch,root,depth} */
	REMAPPR_ELECT_ACT_BECOME_SATELLITE = 1u << 3, /* adopt SATELLITE|ROUTER */
	REMAPPR_ELECT_ACT_SEND_HEARTBEAT   = 1u << 4, /* main: emit HEARTBEAT on the tree */
	REMAPPR_ELECT_ACT_SYNTHESIZE_RELEASES = 1u << 5, /* failover reseed (rule 21) */
	REMAPPR_ELECT_ACT_HID_RELEASE_ALL  = 1u << 6, /* demoting main: all-keys-up to host */
};

struct remappr_election_config {
	struct remappr_election_score self; /* this node's score */
	uint16_t my_node_id;                /* node-id advertised in our BEACON root */
	uint32_t t_elect_ms;                /* campaign window (100 ms, §6) */
	uint32_t heartbeat_ms;              /* main heartbeat period (100 ms, §6) */
	uint8_t  heartbeat_miss_limit;      /* misses before failover (3, §6) */
};

struct remappr_election {
	const struct remappr_election_config *cfg;
	enum remappr_election_state state;
	uint16_t epoch;
	uint16_t main_id;                 /* current main's node-id (valid past CANDIDATE) */
	uint32_t deadline_ms;             /* T_elect expiry */
	uint32_t last_hb_tx_ms;           /* main: last heartbeat sent */
	uint32_t last_hb_rx_ms;           /* satellite: last heartbeat heard */
	struct remappr_election_score best; /* strongest score seen this epoch */
};

/** Initialize to IDLE with the given (const, injected) config. */
void remappr_election_init(struct remappr_election *e,
			   const struct remappr_election_config *cfg);

/**
 * Declare candidacy (call once the transport/link is stable, §6 hysteresis is
 * the glue's gate). Bumps the epoch and starts a campaign. @return actions.
 */
uint32_t remappr_election_start(struct remappr_election *e, uint32_t now_ms);

/** An ELECTION_OFFER arrived from a peer. @return actions. */
uint32_t remappr_election_rx_offer(struct remappr_election *e,
				   const struct remappr_election_offer *o,
				   uint32_t now_ms);

/** A BEACON arrived (a main announced itself). @return actions. */
uint32_t remappr_election_rx_beacon(struct remappr_election *e,
				    const struct remappr_beacon *b,
				    uint32_t now_ms);

/** A main HEARTBEAT of the given epoch arrived (liveness). @return actions. */
uint32_t remappr_election_rx_heartbeat(struct remappr_election *e,
				       uint16_t epoch, uint32_t now_ms);

/** Advance time: fires T_elect, the main heartbeat, and failover. @return actions. */
uint32_t remappr_election_tick(struct remappr_election *e, uint32_t now_ms);

/** Current FSM state. */
enum remappr_election_state remappr_election_state_get(const struct remappr_election *e);

/** Current role bitmask (enum remappr_node_role) derived from the state. */
uint32_t remappr_election_role(const struct remappr_election *e);

/** Current epoch (term). */
uint16_t remappr_election_epoch(const struct remappr_election *e);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_ELECTION_H_ */
