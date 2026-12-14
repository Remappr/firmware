/*
 * ESB peer link core (docs/plans/universal-device-model.md §8.4, D6 part 8b): the
 * ACK-payload link between the two halves of an ESB peer cluster.
 *
 * The follower only transmits (PHY ptx_init) and the hub only receives; all the
 * hub sends rides the ACK of a follower frame, in a one-byte-flagged container.
 * Two pure-C halves, no radio or kernel:
 *
 *  - remappr_plink: the follower core. Pairing, session resume, input sent the
 *    moment it changes (part 4b packets with their capture age), node-bus
 *    chunks, a POLL every keepalive, the channel sweep, and the time samples
 *    the POLL echo gives. Like lib/radio_link it returns action bits plus an
 *    out struct: the glue runs the PHY tx() and hands the verdict and the ACK
 *    payload back through remappr_plink_tx_done(). One frame is in flight; a
 *    frame that got no ACK goes out again byte for byte (radio_phy.h ptx_init).
 *  - remappr_plink_hub: the hub's ACK queue beside lib/dongle_hub. Frames per
 *    pipe, the POLL echo and the resume flag, built into containers and armed
 *    one at a time (radio_phy.h ack_put); a pipe's next new frame proves the
 *    armed one arrived (remappr_plink_hub_delivered()).
 *
 * Container (an ACK payload): byte 0 = REMAPPR_PLINK_F_* flags. With ECHO,
 * REMAPPR_PLINK_ECHO_LEN bytes follow ({u32 LE follower send time, u32 LE hub
 * receive time}) and no frame; otherwise the hub's next radio_proto frame
 * follows, or nothing (a bare RESUME).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PEER_LINK_H_
#define REMAPPR_PEER_LINK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>
#include <remappr/radio_link.h> /* struct remappr_link_bond: the stored bond format */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- container ------------------------------------------------------------- */

/** The hub has more queued for this pipe: poll again at once. */
#define REMAPPR_PLINK_F_MORE   0x01U
/** A POLL echo follows instead of a frame. */
#define REMAPPR_PLINK_F_ECHO   0x02U
/** The hub has no session for this pipe: run the session resume. */
#define REMAPPR_PLINK_F_RESUME 0x04U

#define REMAPPR_PLINK_ECHO_LEN 8U
/** An ACK payload is at most one frame of the ESB cap, flags byte included. */
#define REMAPPR_PLINK_CONTAINER_MAX REMAPPR_RADIO_PKT_MAX
#define REMAPPR_PLINK_FRAME_MAX     (REMAPPR_PLINK_CONTAINER_MAX - 1U)

/* ---- defaults (a zero config field takes these) ----------------------------- */

#define REMAPPR_PLINK_KEEPALIVE_US_DEFAULT  40000U   /**< POLL cadence */
#define REMAPPR_PLINK_LOSS_US_DEFAULT       600000U  /**< no ACK this long = link down */
#define REMAPPR_PLINK_AIR_US_DEFAULT        150U     /**< POLL send -> hub RX stamp */
/** The first part of a sweep goes channel after channel; then one pass a second. */
#define REMAPPR_PLINK_FAST_SWEEP_US         1500000U
#define REMAPPR_PLINK_SLOW_PASS_US          1000000U
/** Gap between handshake polls while the hub works out its reply. */
#define REMAPPR_PLINK_HS_POLL_US            5000U
#define REMAPPR_PLINK_SESSION_RETRY_US      100000U
#define REMAPPR_PLINK_PAIR_RETRY_US         1000000U
/** Empty ACKs after a MORE (or a POLL) before the follower stops nudging. */
#define REMAPPR_PLINK_MORE_EMPTY_MAX        4U

#define REMAPPR_PLINK_STATE_DEPTH 8U /**< queued states per input report */
#define REMAPPR_PLINK_MOUSE_DEPTH 4U
#define REMAPPR_PLINK_POLL_RECS   4U /**< POLLs remembered for their echo */

/* ---- follower --------------------------------------------------------------- */

enum remappr_plink_state {
	/** No bond. Pairs while remappr_plink_pair_start() armed it. */
	REMAPPR_PLINK_UNPAIRED = 0,
	/** Bonded, no ACK lately: sweeping the channel list for the hub. */
	REMAPPR_PLINK_SEARCHING,
	/** Hub found; session resume in flight. */
	REMAPPR_PLINK_SESSION,
	/** Session up: input, node-bus chunks and POLLs flow. */
	REMAPPR_PLINK_LINKED,
};

enum remappr_plink_action {
	REMAPPR_PLINK_ACT_NONE       = 0,
	/** Send out.tx (out.tx_len) on out.tx_pipe, RF channel out.tx_channel, with
	 *  the PHY tx(); then call remappr_plink_tx_done() with its verdict. */
	REMAPPR_PLINK_ACT_TX         = 1u << 0,
	/** Persist out.bond and program its pipe address (PHY set_bond()). */
	REMAPPR_PLINK_ACT_BOND_STORE = 1u << 1,
	/** The state changed (remappr_plink_state_get()). */
	REMAPPR_PLINK_ACT_STATE      = 1u << 2,
	/** A decrypted CTRL downlink is in out.ctrl (out.ctrl_len). */
	REMAPPR_PLINK_ACT_CTRL_RX    = 1u << 3,
	/** The hub revoked the bond: delete the stored one. The core is UNPAIRED. */
	REMAPPR_PLINK_ACT_BOND_CLEAR = 1u << 4,
	/** A time sample: out.time_hub_us on the hub's clock is out.time_local_us
	 *  on ours (the POLL's send time plus the air time). */
	REMAPPR_PLINK_ACT_TIME       = 1u << 5,
};

struct remappr_plink_config {
	uint8_t  device_type;   /**< enum remappr_radio_device_type */
	uint8_t  node_role;     /**< sent in PAIR_REQ (low byte of enum remappr_node_role) */
	uint8_t  device_id[REMAPPR_PAIR_DEVICE_ID_LEN];
	uint16_t proto_min;
	uint16_t proto_max;
	/** The radio channel seed (NULL = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT). */
	const uint8_t *chan_seed;
	uint8_t  chan_seed_count;
	uint32_t keepalive_us;  /**< 0 = default */
	uint32_t loss_us;       /**< 0 = default */
	uint32_t air_us;        /**< 0 = default */
};

struct remappr_plink_out {
	uint8_t tx[REMAPPR_RADIO_PKT_MAX];
	uint8_t tx_len;
	uint8_t tx_pipe;
	uint8_t tx_channel;
	struct remappr_link_bond bond;
	uint8_t ctrl[REMAPPR_RADIO_CTRL_MAX];
	uint8_t ctrl_len;
	uint32_t time_hub_us;
	uint32_t time_local_us;
};

/** The PHY verdict on the frame of the last ACT_TX. */
struct remappr_plink_txres {
	int rc;               /**< tx(): attempts (>= 1) on ACK, else negative */
	const uint8_t *ack;   /**< the ACK payload (the container), NULL if none */
	uint8_t ack_len;
	uint32_t now_us;
};

/** Input states waiting to go: each keeps the time it reached the link. */
struct remappr_plink_stateq {
	uint8_t data[REMAPPR_PLINK_STATE_DEPTH][REMAPPR_RADIO_KBD_PAYLOAD];
	uint32_t at[REMAPPR_PLINK_STATE_DEPTH];
	uint8_t cur[REMAPPR_RADIO_KBD_PAYLOAD]; /**< newest state handed in */
	uint8_t head;
	uint8_t count;
	bool seen;     /**< a state was ever handed in: re-sent on every relink */
};

struct remappr_plink_ctrlq {
	uint8_t data[CONFIG_REMAPPR_PEER_LINK_CTRL_DEPTH][REMAPPR_RADIO_CTRL_MAX];
	uint8_t len[CONFIG_REMAPPR_PEER_LINK_CTRL_DEPTH];
	uint8_t head;
	uint8_t count;
};

/** What the frame in flight is, so its ACK retires the right thing. */
enum remappr_plink_kind {
	REMAPPR_PLINK_K_NONE = 0,
	REMAPPR_PLINK_K_HANDSHAKE, /**< PAIR_REQ / PAIR_CONFIRM / SESSION_REQ */
	REMAPPR_PLINK_K_HS_POLL,   /**< empty PAIR frame: collects a handshake reply */
	REMAPPR_PLINK_K_POLL,
	REMAPPR_PLINK_K_INPUT,
	REMAPPR_PLINK_K_CTRL,
	/** empty PAIR frame on the bonded pipe: collects the next container
	 *  (MORE, a POLL's echo) or proves the last one arrived. No echo. */
	REMAPPR_PLINK_K_NUDGE,
};

struct remappr_plink {
	struct remappr_plink_config cfg;
	enum remappr_plink_state state;

	bool want_pair;
	bool bonded;
	struct remappr_pair_dev pair;
	struct remappr_session session;
	struct remappr_link_bond bond;

	/* The frame in flight. failed: it went unACKed at least once. */
	uint8_t  pend[REMAPPR_RADIO_PKT_MAX];
	uint8_t  pend_len;
	uint8_t  pend_pipe;
	uint8_t  pend_kind;      /**< enum remappr_plink_kind */
	bool     pend_failed;
	uint32_t pend_poll_t1;   /**< a POLL's send time */

	/* Channels: list = the seed; chan = index in use. */
	uint8_t  chans[REMAPPR_LINK_SEED_MAX];
	uint8_t  chan_count;
	uint8_t  chan;
	bool     sweeping;       /**< SEARCHING: the sweep below is running */
	uint32_t sweep_since;    /**< when the sweep began */
	uint8_t  pass_left;      /**< channels left in the current pass */
	uint32_t pass_since;     /**< when the current pass began */
	uint32_t sweep_wait_until; /**< slow sweep: next pass not before */

	uint32_t last_ack_us;
	uint32_t last_poll_us;
	uint32_t hs_since;       /**< the handshake in flight was issued */
	uint32_t hs_poll_at;     /**< next handshake poll not before */
	bool     hs_reply_owed;  /**< handshake sent and ACKed: poll for the reply */
	/* The hub holds ONE ACK payload until our next frame proves it arrived,
	 * and fills the slot again only after that frame. So the follower nudges:
	 * for MORE, for a POLL's echo, and once after any container (to free the
	 * slot for what the hub queues next). */
	bool     more;
	bool     echo_wait;      /**< a POLL went: its echo comes next */
	bool     deliver_owed;   /**< a container came: the next frame proves it */
	uint8_t  more_empty;     /**< empty ACKs while waiting for MORE or the echo */

	struct {
		uint32_t t1;
		bool first_try;
	} polls[REMAPPR_PLINK_POLL_RECS];
	uint8_t  poll_next;

	/* Input: KBD_STATE, KBD_EXT, CONSUMER, SYSTEM (in that order), mouse. */
	struct remappr_plink_stateq st[4];
	struct remappr_radio_mouse mouse[REMAPPR_PLINK_MOUSE_DEPTH];
	uint32_t mouse_at[REMAPPR_PLINK_MOUSE_DEPTH];
	uint8_t  mouse_head;
	uint8_t  mouse_count;

	struct remappr_plink_ctrlq ctrl;

	uint32_t stat_mic_fail;
	uint16_t stat_tx_fail;
	uint16_t stat_sweeps;
};

/** Start. @p bond restores a stored bond (NULL = factory-new). @p link must be
 *  zero-initialized (PSA handle hygiene, radio_crypto.h).
 *  @return REMAPPR_RP_OK or REMAPPR_RP_EINVAL. */
int remappr_plink_init(struct remappr_plink *link, const struct remappr_plink_config *cfg,
		       const struct remappr_link_bond *bond);

/** Tear down session and pairing (zeroizes secrets). */
void remappr_plink_reset(struct remappr_plink *link);

enum remappr_plink_state remappr_plink_state_get(const struct remappr_plink *link);

/** Arm (or disarm) pairing on an unbonded link. @return REMAPPR_RP_OK or
 *  REMAPPR_RP_EINVAL when bonded. */
int remappr_plink_pair_start(struct remappr_plink *link, bool arm);

/** Forget the bond (the glue deletes the stored one) and go UNPAIRED. */
void remappr_plink_unpair(struct remappr_plink *link);

/** A new full state for @p report: KBD_STATE, KBD_EXT, CONSUMER or SYSTEM,
 *  its fixed payload length. Queued behind the states not yet sent; a full
 *  queue replaces its newest. @return REMAPPR_RP_OK or REMAPPR_RP_EINVAL. */
int remappr_plink_input_state(struct remappr_plink *link, uint8_t report,
			      const uint8_t *payload, uint32_t now_us);

/** Mouse motion and buttons: summed into the newest unsent frame with the same
 *  buttons, else a new frame. @return REMAPPR_RP_OK or REMAPPR_RP_EINVAL. */
int remappr_plink_input_mouse(struct remappr_plink *link,
			      const struct remappr_radio_mouse *m, uint32_t now_us);

/** Queue a CTRL frame (a node-bus 0xE3 chunk), sealed when it goes.
 *  @return REMAPPR_RP_OK, REMAPPR_RP_ENOSPC when full, REMAPPR_RP_EINVAL. */
int remappr_plink_send_ctrl(struct remappr_plink *link, const uint8_t *frame, size_t len);

/** Run timers and pick the next frame. @return action bits or negative err. */
int remappr_plink_service(struct remappr_plink *link, uint32_t now_us,
			  struct remappr_plink_out *out);

/** Feed the PHY verdict of the last ACT_TX. @return action bits or negative err. */
int remappr_plink_tx_done(struct remappr_plink *link, const struct remappr_plink_txres *res,
			  struct remappr_plink_out *out);

/** µs until remappr_plink_service() has work (0 = now). */
uint32_t remappr_plink_next_wakeup(const struct remappr_plink *link, uint32_t now_us);

/** Where both halves start on the channel list of @p count: from the bond's
 *  shared base address, the same on every pipe of a hub. */
uint8_t remappr_plink_chan_start(const uint8_t addr_base[REMAPPR_PAIR_ADDR_LEN],
				 uint8_t count);

/* ---- hub ACK queue ------------------------------------------------------------ */

#if defined(CONFIG_REMAPPR_DONGLE_HUB)
struct remappr_hub;

#define REMAPPR_PLINK_HUB_PIPES     (REMAPPR_RADIO_MAX_DEVICES + 1U)
/** An armed payload whose pipe is silent this long yields to another pipe. */
#define REMAPPR_PLINK_HUB_STALE_US  100000U
/** The same for the pairing pipe: a pairer polls every REMAPPR_PLINK_HS_POLL_US,
 *  and one that got its DONE never comes back there. */
#define REMAPPR_PLINK_HUB_STALE_PAIR_US 20000U

enum remappr_plink_hub_verdict {
	REMAPPR_PLINK_HUB_IDLE = 0,
	/** ack_put(out.pipe, out.buf, out.len); on 0 call remappr_plink_hub_armed(). */
	REMAPPR_PLINK_HUB_ARM  = 1,
	/** ack_drop(); then remappr_plink_hub_dropped(). */
	REMAPPR_PLINK_HUB_DROP = 2,
};

enum remappr_plink_hub_item {
	REMAPPR_PLINK_HUB_I_FRAME = 0,
	REMAPPR_PLINK_HUB_I_ECHO,
	REMAPPR_PLINK_HUB_I_FLAGS, /**< a bare RESUME */
};

struct remappr_plink_hub_out {
	uint8_t pipe;
	uint8_t item;      /**< enum remappr_plink_hub_item */
	uint8_t buf[REMAPPR_PLINK_CONTAINER_MAX];
	uint8_t len;
	uint8_t seq;       /**< FRAME: which queued frame */
	uint32_t echo_t1;  /**< ECHO: the echoed send time */
};

struct remappr_plink_hub {
	struct {
		uint8_t pipe;
		uint8_t len;
		uint8_t seq;
		uint8_t data[REMAPPR_PLINK_FRAME_MAX];
	} q[CONFIG_REMAPPR_PEER_LINK_HUB_DEPTH];
	uint8_t  count;
	uint8_t  next_seq;
	uint32_t echo_t1[REMAPPR_PLINK_HUB_PIPES];
	uint32_t echo_t2[REMAPPR_PLINK_HUB_PIPES];
	uint32_t heard_us[REMAPPR_PLINK_HUB_PIPES];
	uint16_t echo_mask;
	uint16_t resume_mask;
	uint16_t blocked_mask;  /**< dropped there: no ack_put until its next frame */
	bool     armed;
	struct remappr_plink_hub_out armed_out;
	uint32_t armed_us;
	uint8_t  rr;            /**< next pipe to look at first */
};

void remappr_plink_hub_init(struct remappr_plink_hub *h);

/** Queue a hub frame (a PAIR reply, a sealed CTRL or REVOKE) for @p pipe. A
 *  session reply on a bonded pipe first flushes what the old session left
 *  there. @return REMAPPR_RP_OK, REMAPPR_RP_ENOSPC, REMAPPR_RP_ETOOLONG. */
int remappr_plink_hub_push(struct remappr_plink_hub *h, uint8_t pipe,
			   const uint8_t *frame, size_t len);

/** A POLL from @p pipe sent at @p t1 (its clock) was heard at @p t2 (ours). */
void remappr_plink_hub_echo(struct remappr_plink_hub *h, uint8_t pipe, uint32_t t1,
			    uint32_t t2);

/** After remappr_hub_rx() of a frame from @p pipe: it may be armed again, and a
 *  bonded pipe the hub has no session for is told to resume. */
void remappr_plink_hub_heard(struct remappr_plink_hub *h, const struct remappr_hub *hub,
			     uint8_t pipe, uint32_t now_us);

/** The PHY's delivered callback: the armed payload of @p pipe arrived. */
void remappr_plink_hub_delivered(struct remappr_plink_hub *h, uint8_t pipe);

/** What to do with the PHY now. */
enum remappr_plink_hub_verdict remappr_plink_hub_next(struct remappr_plink_hub *h,
						      uint32_t now_us,
						      struct remappr_plink_hub_out *out);

/** ack_put() took @p out (from the last remappr_plink_hub_next()). */
void remappr_plink_hub_armed(struct remappr_plink_hub *h,
			     const struct remappr_plink_hub_out *out, uint32_t now_us);

/** ack_drop() ran. */
void remappr_plink_hub_dropped(struct remappr_plink_hub *h);
#endif /* CONFIG_REMAPPR_DONGLE_HUB */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_PEER_LINK_H_ */
