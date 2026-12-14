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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
	REMAPPR_ROLE_FOLLOWER       = 1u << 2,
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
/** Largest ELECTION_OFFER payload: the fixed part plus a full UID. */
#define REMAPPR_ELECTION_OFFER_WIRE_MAX \
	(REMAPPR_ELECTION_OFFER_WIRE_MIN + REMAPPR_HELLO_UID_MAX)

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

/* ---- MAIN_HANDOVER payload (CONTROL type REMAPPR_PKT_MAIN_HANDOVER) ------- *
 * A voluntarily demoting main floods this before going HID-silent, so the
 * successor reseeds without dropping or sticking keys (§6, rule 21). It carries
 * the live behavior state: active layer mask, pending tap-hold/combo decisions,
 * and the pressed-key (HID usage) set.
 *
 * Wire layout (LE):
 *   0  u16 epoch
 *   2  u32 active_layers                      (layer bitmask)
 *   6  u8  pending_count                       (<= REMAPPR_HANDOVER_MAX_PENDING)
 *   7  pending_count * 3 bytes: { u16 key_id, u8 kind }
 *   .. u8  pressed_count                        (<= REMAPPR_HANDOVER_MAX_PRESSED)
 *   .. pressed_count * 2 bytes: { u16 hid_usage }
 */
#define REMAPPR_HANDOVER_WIRE_MIN   8 /* epoch + layers + both counts, empty sets */
#define REMAPPR_HANDOVER_MAX_PENDING 16
#define REMAPPR_HANDOVER_MAX_PRESSED 32

/* Kind of an undecided behavior awaiting resolution at handover. */
enum remappr_handover_kind {
	REMAPPR_HO_KIND_NONE     = 0,
	REMAPPR_HO_KIND_TAP_HOLD = 1,
	REMAPPR_HO_KIND_COMBO    = 2,
};

struct remappr_handover_pending {
	uint16_t key_id; /* behavior key position (matrix index) */
	uint8_t  kind;   /* enum remappr_handover_kind */
};

struct remappr_main_handover {
	uint16_t epoch;
	uint32_t active_layers;
	uint8_t  pending_count;
	struct remappr_handover_pending pending[REMAPPR_HANDOVER_MAX_PENDING];
	uint8_t  pressed_count;
	uint16_t pressed[REMAPPR_HANDOVER_MAX_PRESSED]; /* HID usages held down */
};

int remappr_main_handover_encode(const struct remappr_main_handover *h,
				 uint8_t *out, size_t out_cap);
int remappr_main_handover_decode(const uint8_t *in, size_t len,
				 struct remappr_main_handover *h);

/* ==========================================================================
 * Election FSM (§6)
 * ========================================================================== *
 *   IDLE --start--> CANDIDATE --(T_elect, still best)--> MAIN
 *                       |  \--(a better offer won)-----> FOLLOWER
 *   MAIN --(higher-epoch beacon from another root)------> FOLLOWER (+release host)
 *   FOLLOWER --(heartbeats stop)----------------------> CANDIDATE (epoch+1)
 *   FOLLOWER --(own host link, every challenge_ms)----> re-offer (main may hand over)
 *
 * Higher epoch always wins; stale-epoch messages are discarded (§6).
 */

enum remappr_election_state {
	REMAPPR_ELECT_IDLE = 0,
	REMAPPR_ELECT_CANDIDATE, /* campaigning, T_elect running */
	REMAPPR_ELECT_MAIN,      /* won — CLUSTER_MAIN */
	REMAPPR_ELECT_FOLLOWER, /* following a stronger main */
};

/** Actions the FSM asks the glue to perform (bitmask, ascending-bit order). */
enum remappr_election_action {
	REMAPPR_ELECT_ACT_NONE             = 0,
	REMAPPR_ELECT_ACT_BROADCAST_OFFER  = 1u << 0, /* send ELECTION_OFFER{epoch,score} */
	REMAPPR_ELECT_ACT_BECOME_MAIN      = 1u << 1, /* adopt CLUSTER_MAIN */
	REMAPPR_ELECT_ACT_FLOOD_BEACON     = 1u << 2, /* flood BEACON{epoch,root,depth} */
	REMAPPR_ELECT_ACT_BECOME_FOLLOWER = 1u << 3, /* adopt FOLLOWER|ROUTER */
	REMAPPR_ELECT_ACT_SEND_HEARTBEAT   = 1u << 4, /* main: emit HEARTBEAT on the tree */
	REMAPPR_ELECT_ACT_SYNTHESIZE_RELEASES = 1u << 5, /* failover reseed (rule 21) */
	REMAPPR_ELECT_ACT_HID_RELEASE_ALL  = 1u << 6, /* demoting main: all-keys-up to host */
	REMAPPR_ELECT_ACT_SEND_HANDOVER    = 1u << 7, /* main: flood MAIN_HANDOVER{state} (§6) */
};

struct remappr_election_config {
	struct remappr_election_score self; /* this node's score */
	uint16_t my_node_id;                /* node-id advertised in our BEACON root */
	uint32_t t_elect_ms;                /* campaign window (100 ms, §6) */
	uint32_t heartbeat_ms;              /* main heartbeat period (100 ms, §6) */
	uint8_t  heartbeat_miss_limit;      /* misses before failover (3, §6) */

	/* ---- hysteresis / graceful handover (§6) — all 0 = disabled --------- *
	 * Anti-flap timing. With every field zero the FSM behaves exactly as the
	 * un-hysteresed core: candidacy is ungated and a stronger same-epoch offer
	 * demotes the main immediately. */
	uint32_t candidacy_stable_ms;       /* link must be stable this long before
					     * a node may campaign (500 ms, §6) */
	uint32_t demotion_delay_ms;         /* hold a working main this long after a
					     * better candidate appears before the
					     * voluntary handover (~1000 ms, §6) */
	uint32_t handover_min_interval_ms;  /* min spacing between voluntary
					     * handovers — migration rate limit (§6) */
	uint32_t challenge_ms;              /* a follower with a host link of its own
					     * (self.transport_class above NONE)
					     * re-sends its offer this often, so a
					     * main without one hands over (0 = never) */
};

struct remappr_election {
	const struct remappr_election_config *cfg;
	enum remappr_election_state state;
	uint16_t epoch;
	uint16_t main_id;                 /* current main's node-id (valid past CANDIDATE) */
	uint32_t deadline_ms;             /* T_elect expiry */
	uint32_t last_hb_tx_ms;           /* main: last heartbeat sent */
	uint32_t last_hb_rx_ms;           /* follower: last heartbeat heard */
	struct remappr_election_score best; /* strongest score seen this epoch */

	/* ---- hysteresis / graceful handover state (§6) --------------------- */
	bool     link_up;                 /* transport currently enumerated/up */
	uint32_t link_since_ms;           /* when link last came up (valid if link_up) */
	bool     demote_pending;          /* main: a voluntary handover is armed */
	uint32_t demote_at_ms;            /* main: scheduled handover time */
	struct remappr_election_score demote_to; /* the better candidate we yield to */
	bool     handed_over;             /* a voluntary handover has happened */
	uint32_t last_handover_ms;        /* time of the last voluntary handover */
	uint32_t last_challenge_ms;       /* follower: last challenge offer sent */
};

/** Initialize to IDLE with the given (const, injected) config. */
void remappr_election_init(struct remappr_election *e,
			   const struct remappr_election_config *cfg);

/** The transport/link came up (start the candidacy-stability timer, §6). */
void remappr_election_link_up(struct remappr_election *e, uint32_t now_ms);

/** The transport/link went down (resets the stability timer, §6). */
void remappr_election_link_down(struct remappr_election *e, uint32_t now_ms);

/**
 * Hysteresis gate (§6): true once the link has been continuously stable for
 * cfg->candidacy_stable_ms. Always true when candidacy_stable_ms is 0 (gate
 * disabled). The glue calls this before remappr_election_start().
 */
bool remappr_election_can_campaign(const struct remappr_election *e,
				   uint32_t now_ms);

/**
 * Declare candidacy. Bumps the epoch and starts a campaign. Honours the §6
 * hysteresis gate: returns ACT_NONE (no state change) if the link has not been
 * stable for cfg->candidacy_stable_ms. @return actions.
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
