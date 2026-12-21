/*
 * Remappr node-bus RUNTIME state machines + queues (split from node_proto.h,
 * Phase F) — the join pipeline FSM (§12), packet-forwarding decision (§11) and
 * per-link TX queue (§11). Pure logic over the wire types in node_proto_msg.h:
 * the glue (subsys/remappr/node_bus) injects events + wall clock and performs
 * the returned actions; the cluster simulator drives the same FSM with virtual
 * time. Include <remappr/node_proto.h> for the codec + this together.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_NODE_PROTO_STATE_H_
#define REMAPPR_NODE_PROTO_STATE_H_

#include <remappr/node_proto_msg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * Join pipeline state machine (§12)
 * ========================================================================== *
 * The main's per-downstream-port view of a joining node. Pure logic: the glue
 * (subsys/remappr/node_bus) injects events and the wall clock (now_ms) and
 * performs the returned actions; the cluster simulator drives the same FSM with
 * virtual time. One bus port owns one struct remappr_join.
 *
 *   IDLE --detect--> DEBOUNCE --(timeout)--> HELLO_WAIT --hello-->
 *   TIME_SYNC --time_synced--> CONFIG_CHECK --hash--> READY | CONFIG_SYNC->READY
 *
 * DETECT deassert from any state returns to IDLE; from READY it also emits
 * SYNTHESIZE_RELEASES so the departed subtree leaves no stuck keys (rule 21).
 * A HELLO whose version range does not overlap drives GO_INCOMPATIBLE / the
 * INCOMPATIBLE state — the node never half-joins (§36).
 */

enum remappr_join_state {
	REMAPPR_JOIN_IDLE = 0,
	REMAPPR_JOIN_DEBOUNCE,   /**< DETECT asserted, waiting out the bounce window */
	REMAPPR_JOIN_HELLO_WAIT, /**< port open, our HELLO sent, awaiting theirs */
	REMAPPR_JOIN_TIME_SYNC,  /**< short-ID assigned, time-sync in progress */
	REMAPPR_JOIN_CONFIG_CHECK, /**< time synced, awaiting the config hash */
	REMAPPR_JOIN_CONFIG_SYNC,  /**< config mismatch, pulling the blob */
	REMAPPR_JOIN_READY,        /**< operational — input events accepted */
	REMAPPR_JOIN_INCOMPATIBLE, /**< no common version; IDLE until unplug (§36) */
};

/** Actions the FSM asks the glue to perform — a bitmask, since one event can
 *  trigger several (e.g. a good HELLO assigns the short-ID and starts time-sync).
 *  The glue should perform them in ascending bit order. */
enum remappr_join_action {
	REMAPPR_JOIN_ACT_NONE              = 0,
	REMAPPR_JOIN_ACT_OPEN_AND_HELLO    = 1u << 0, /**< open port @ control baud, send HELLO */
	REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID   = 1u << 1, /**< send the assigned short-ID */
	REMAPPR_JOIN_ACT_START_TIME_SYNC   = 1u << 2,
	REMAPPR_JOIN_ACT_REQUEST_CONFIG_SYNC = 1u << 3,
	REMAPPR_JOIN_ACT_MARK_READY        = 1u << 4, /**< port is READY (expect STATE_SNAPSHOT) */
	REMAPPR_JOIN_ACT_SYNTHESIZE_RELEASES = 1u << 5, /**< release the departed subtree's keys */
	REMAPPR_JOIN_ACT_SWAP_AND_RETRY    = 1u << 6, /**< auto-crossover: swap TX/RX, resend HELLO */
	REMAPPR_JOIN_ACT_GO_INCOMPATIBLE   = 1u << 7, /**< report + idle, version mismatch */
};

/** Per-port join parameters (injected, const for the port's lifetime). */
struct remappr_join_config {
	uint32_t debounce_ms;      /**< DETECT debounce window (20–50 ms, §11) */
	uint32_t hello_timeout_ms; /**< HELLO reply wait before crossover retry */
	uint16_t local_proto_min;  /**< our advertised version range (§36) */
	uint16_t local_proto_max;
	uint16_t assign_short_id;  /**< short-ID the main assigns this node */
	uint32_t local_config_hash; /**< current cluster config hash (§19) */
};

struct remappr_join {
	const struct remappr_join_config *cfg;
	enum remappr_join_state state;
	uint32_t deadline_ms;     /**< debounce / HELLO-timeout / join-step expiry */
	uint16_t negotiated_ver;  /**< valid once past HELLO_WAIT */
	uint16_t short_id;        /**< assigned short-ID (== cfg->assign_short_id) */
	bool     crossover_tried; /**< auto-crossover probe already attempted */
};

/** Initialize a port's join FSM to IDLE with the given config. */
void remappr_join_init(struct remappr_join *j,
		       const struct remappr_join_config *cfg);

/** DETECT line change (true = node present). @return action bitmask. */
uint32_t remappr_join_detect(struct remappr_join *j, bool asserted,
			     uint32_t now_ms);

/** A HELLO arrived from the peer. @return action bitmask. */
uint32_t remappr_join_hello(struct remappr_join *j,
			    const struct remappr_hello *remote, uint32_t now_ms);

/** Time-sync completed (§23). @return action bitmask. */
uint32_t remappr_join_time_synced(struct remappr_join *j, uint32_t now_ms);

/** The peer's config hash (from a heartbeat). @return action bitmask. */
uint32_t remappr_join_config_hash(struct remappr_join *j, uint32_t remote_hash,
				  uint32_t now_ms);

/** CONFIG_SYNC pull finished (§19). @return action bitmask. */
uint32_t remappr_join_config_synced(struct remappr_join *j, uint32_t now_ms);

/** Advance time — fires debounce expiry and HELLO timeouts. @return action bitmask. */
uint32_t remappr_join_tick(struct remappr_join *j, uint32_t now_ms);

/** How long the time sync, then the config check, may each take. */
#define REMAPPR_JOIN_STEP_MS 2000U

/** True when a join got past HELLO but the next step never came: the assignment
 *  or its answer was lost while the peer stayed alive. The caller tears the port
 *  down (its short-id too) and probes again. */
bool remappr_join_stalled(const struct remappr_join *j, uint32_t now_ms);

/** True once the port has reached READY. */
bool remappr_join_is_ready(const struct remappr_join *j);

/* ==========================================================================
 * Packet forwarding decision (§11)
 * ========================================================================== *
 * Intermediate nodes forward packets, they do not run behavior on them. These
 * helpers decide the disposition of a deframed packet; the glue maps the verdict
 * to physical ports using its topology (parent port for upstream, all-but-ingress
 * for a flood). No routing table is needed at this layer.
 */
enum remappr_fwd {
	REMAPPR_FWD_DROP    = 0, /**< discard (TTL expired, not for us) */
	REMAPPR_FWD_CONSUME,     /**< deliver locally, do not forward */
	REMAPPR_FWD_FORWARD,     /**< forward onward, do not deliver locally */
	REMAPPR_FWD_FLOOD,       /**< deliver locally AND forward (broadcast) */
};

/**
 * Disposition of an INPUT_EVENT (§11): input flows child -> main, so the main
 * consumes it and every other node forwards it upstream.
 */
enum remappr_fwd remappr_forward_input(bool is_main);

/**
 * Disposition of a CONTROL frame for the node @p my_node_id. Unicast to us is
 * CONSUMEd; broadcast is FLOODed (and also consumed); anything else is FORWARDed
 * toward its destination. Forwarding/flooding decrements @p h->hop_limit; a frame
 * that would forward with hop_limit already 0 is DROPped (loop/TTL guard).
 * @p h->hop_limit is mutated in place when the verdict forwards.
 */
enum remappr_fwd remappr_forward_control(struct remappr_ctrl_header *h,
					 uint16_t my_node_id);

/* ==========================================================================
 * Per-link TX queue (§11)
 * ========================================================================== *
 * Bounded, caller-provided storage (no allocation). Two traffic classes with
 * distinct overflow policy: INPUT is lossy (drop the OLDEST queued input and
 * bump a sticky counter — newer key state supersedes older), CONTROL is lossless
 * (a full queue back-pressures the caller, REMAPPR_NP_EFULL, and is never
 * dropped). Pushing never blocks the scan/engine thread.
 */

/** Each slot holds one fully-framed packet (largest is a CONTROL frame). */
#define REMAPPR_TX_SLOT_SIZE REMAPPR_CTRL_FRAME_MAX

enum remappr_tx_class {
	REMAPPR_TX_INPUT   = 0,
	REMAPPR_TX_CONTROL = 1,
};

struct remappr_tx_slot {
	uint8_t  cls;  /**< enum remappr_tx_class */
	uint16_t len;
	uint8_t  data[REMAPPR_TX_SLOT_SIZE];
};

struct remappr_tx_queue {
	struct remappr_tx_slot *slots; /**< caller-owned array of @p cap slots */
	uint16_t cap;
	uint16_t count;
	uint16_t head;          /**< index of the oldest queued slot */
	uint32_t input_drops;   /**< sticky count of dropped input events */
};

/** Initialize a queue over caller-provided @p slots (@p cap entries). */
void remappr_tx_queue_init(struct remappr_tx_queue *q,
			   struct remappr_tx_slot *slots, uint16_t cap);

/**
 * Enqueue a framed packet. INPUT never fails: on overflow it drops the oldest
 * queued input (or itself if only CONTROL is queued) and bumps input_drops.
 * CONTROL returns REMAPPR_NP_EFULL when the queue is full (back-pressure).
 * @return REMAPPR_NP_OK, REMAPPR_NP_EFULL, or REMAPPR_NP_E* on a bad argument.
 */
int remappr_tx_queue_push(struct remappr_tx_queue *q, const uint8_t *frame,
			  uint16_t len, enum remappr_tx_class cls);

/**
 * Dequeue the oldest packet into @p out. @return its length (>0), or
 * REMAPPR_NP_EEMPTY if the queue is empty / REMAPPR_NP_ENOSPC if @p out is small.
 * @p out_cls (optional) receives the traffic class.
 */
int remappr_tx_queue_pop(struct remappr_tx_queue *q, uint8_t *out,
			 uint16_t out_cap, enum remappr_tx_class *out_cls);

/** Number of queued packets. */
uint16_t remappr_tx_queue_count(const struct remappr_tx_queue *q);

/** Sticky count of input events dropped to overflow since init. */
uint32_t remappr_tx_queue_input_drops(const struct remappr_tx_queue *q);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_NODE_PROTO_STATE_H_ */
