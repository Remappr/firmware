/*
 * Remappr device-side 2.4 GHz link core (architecture plan §15/§16/§17, M7).
 * The transmitter brain that talks to lib/dongle_hub across the air: beacon
 * tracking (hop map + epoch anchor), the pairing and session-resume
 * handshakes, and the TDMA-slotted input transmit path (keyboard k-repeat +
 * keepalive, mouse delta accumulation, consumer/system full-state repeats).
 *
 * Pure C over radio_proto + radio_crypto, injected time, no radio or kernel
 * dependency — the glue (subsys/remappr/radio_link backends: in-process ESB
 * or the SPI coprocessor, §13) feeds received frames and the clock, executes
 * the emitted TX/listen/persist actions, and owns all radio scheduling
 * hardware. Unit-tested on native_sim end-to-end against the real hub.
 *
 * Clock contract (§15): all times are LOCAL device µs (u32). The core keeps
 * an epoch offset from the last beacon (epoch = local + offset) and converts
 * slot times back to local. remappr_tdma_next_slot() is not wrap-safe, but
 * the dongle re-zeroes its epoch long before 2^32 and the device re-anchors
 * on every received beacon, so the math only ever runs near the anchor.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RADIO_LINK_H_
#define REMAPPR_RADIO_LINK_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>
#include <remappr/radio_crypto.h>
#include <remappr/relay_stats.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- states ----------------------------------------------------------------- */

enum remappr_link_state {
	/** No bond. Pairs only while the glue arms remappr_link_pair_start(). */
	REMAPPR_LINK_UNPAIRED = 0,
	/** Bonded but no beacon anchor — hunting channels for the dongle. */
	REMAPPR_LINK_SEARCHING,
	/** Synced; session resume (or pairing tail) handshake in flight. */
	REMAPPR_LINK_SESSION,
	/** Session up — input flows in our TDMA slots. */
	REMAPPR_LINK_LINKED,
};

/* ---- actions ----------------------------------------------------------------- */

/** What the glue must do after a call — a bitmask plus out-params below. */
enum remappr_link_action {
	REMAPPR_LINK_ACT_NONE       = 0,
	/** Transmit out.tx (out.tx_len bytes) NOW on ESB pipe out.tx_pipe
	 *  (0 = pairing/beacon address, else our bonded pipe address) on RF
	 *  channel out.tx_channel. */
	REMAPPR_LINK_ACT_TX         = 1u << 0,
	/** Persist out.bond (pairing completed). The core already moved on to
	 *  session establishment. */
	REMAPPR_LINK_ACT_BOND_STORE = 1u << 1,
	/** link state changed — query remappr_link_state_get() (LED/log). */
	REMAPPR_LINK_ACT_STATE      = 1u << 2,
	/** Retune the receiver to out.listen_channel (hop follow / scan). */
	REMAPPR_LINK_ACT_LISTEN     = 1u << 3,
	/** A decrypted inbound control frame is in out.ctrl (out.ctrl_len bytes) —
	 *  a verbatim 0xE2 RUCP frame relayed from the app via the dongle (§6).
	 *  Deliver it to the control-protocol bridge; the sealed uplink reply goes
	 *  back through remappr_link_send_ctrl(). */
	REMAPPR_LINK_ACT_CTRL_RX    = 1u << 4,
	/** The node forgot its bond and re-armed pairing (sustained resume failure
	 *  while synced, §17 re-pair, or a dongle REVOKE). The glue must DELETE the
	 *  persisted bond and clear the cached short-id; the core is already UNPAIRED
	 *  + want_pair and will pair fresh on the next open window. */
	REMAPPR_LINK_ACT_BOND_CLEAR = 1u << 5,
	/** The channels this node remembers changed (a beacon brought a new hop
	 *  map): persist remappr_link_chanmem() next to the bond. */
	REMAPPR_LINK_ACT_CHMEM_STORE = 1u << 6,
};

/* ---- remembered channels ------------------------------------------------------ */

/** Channels kept besides the current map: every map channel ever heard from
 *  this dongle (its changes only pull from its pool, so this converges on it). */
#define REMAPPR_LINK_KNOWN_MAX 32U
/** Longest channel seed a config may give (the dongle's seed is map + pool). */
#define REMAPPR_LINK_SEED_MAX  32U

/**
 * What a bonded node remembers about its dongle's channels, so a reboot finds
 * the dongle in one hop cycle instead of sweeping the band. Kept per bond:
 * forgetting the bond forgets it.
 */
struct remappr_link_chanmem {
	uint8_t map_gen;                         /**< generation of @ref map */
	uint8_t map_count;                       /**< 0 = nothing remembered */
	uint8_t map[REMAPPR_RADIO_HOP_MAX];      /**< last hop map heard */
	uint8_t known_count;
	uint8_t known[REMAPPR_LINK_KNOWN_MAX];   /**< every map channel heard */
};

/** Stored form: {u8 version(=1), u8 map_gen, u8 map_count, u8 map[HOP_MAX],
 *  u8 known_count, u8 known[KNOWN_MAX]} (unused tail bytes zero). */
#define REMAPPR_LINK_CHANMEM_LEN (4U + REMAPPR_RADIO_HOP_MAX + REMAPPR_LINK_KNOWN_MAX)

/** Encode @p mem into @p out. @return REMAPPR_LINK_CHANMEM_LEN or a negative err. */
int remappr_link_chanmem_encode(const struct remappr_link_chanmem *mem,
				uint8_t *out, size_t cap);

/** Decode a stored record; refuses an unknown version, bad counts or a channel
 *  over REMAPPR_RADIO_CHANNEL_MAX. @return REMAPPR_RP_OK or a negative err. */
int remappr_link_chanmem_decode(const uint8_t *in, size_t len,
				struct remappr_link_chanmem *mem);

/** A stored bond: everything needed to come back after a reboot. */
struct remappr_link_bond {
	uint16_t version;              /**< negotiated §36 protocol version */
	uint8_t  device_type;          /**< enum remappr_radio_device_type */
	struct remappr_pair_link link; /**< pipe + ESB address assignment */
	uint8_t  ltk[REMAPPR_RADIO_LTK_LEN];
	/** RUCP §6 self relay address. The dongle assigns it at bond time and,
	 *  for a node bonded directly to the dongle, it equals link.pipe (a
	 *  stable 1..7 address — see dongle_hub bond accept). The pairing wire
	 *  is frozen and does NOT carry it, so the node derives it from the
	 *  assigned pipe; the field persists it so a future control-plane
	 *  reassignment (short_id != pipe) survives a reboot. 0 = unassigned. */
	uint16_t short_id;
};

/** Out-parameters for one call. Valid per the returned action bits. */
struct remappr_link_out {
	uint8_t tx[REMAPPR_RADIO_PKT_MAX];
	uint8_t tx_len;
	uint8_t tx_pipe;
	uint8_t tx_channel;
	struct remappr_link_bond bond;
	uint8_t listen_channel;
	/* With ACT_TX: keep the radio transmitting after this frame instead of
	 * going back to receive (radio_phy.h tx_hold). Set while a poll window is
	 * open, outside the beacon's neighbourhood; ACT_LISTEN ends it. */
	bool tx_hold;
	/* Decrypted inbound control frame (RUCP §6 relay), valid on ACT_CTRL_RX:
	 * the verbatim 0xE2 RUCP frame the dongle sealed toward this node. */
	uint8_t ctrl[REMAPPR_RADIO_CTRL_MAX];
	uint8_t ctrl_len;
};

/* ---- configuration ----------------------------------------------------------- */

/** Beacon-loss default: 75 of the 8 ms periods = 600 ms (§15 supervision).
 *  Sized to ride out the brief §16 hop-rendezvous beacon gaps a receiver hits
 *  every few seconds (measured ~230-330 ms on the split-tier bench). Tripping
 *  SEARCHING on one of those tears the crypto session and drops any in-flight §6
 *  relay reply → the dongle §10-times-out (ERR_STATE), so a multi-round-trip
 *  read like GET_KEY_LAYOUT never completes over the relay. 600 ms rides the gap
 *  yet stays under the 1 s relay timeout, so real link loss is still caught. */
#define REMAPPR_LINK_BEACON_LOSS_US_DEFAULT 600000U
/** A sync loss shorter than this resumes on the session the dongle still holds
 *  (it keeps a node's session across silence): no handshake, and the control
 *  replies staged under it still go out. Longer, or with a rekey due, the node
 *  re-establishes as before. */
#define REMAPPR_LINK_FAST_RESUME_US 2000000U
/** Handshake retry default: re-send REQ after this many beacon periods
 *  without the expected response. */
#define REMAPPR_LINK_RETRY_PERIODS_DEFAULT  10U
/** §6 relay CTRL reply: re-sends (at the RETRY_PERIODS cadence) before the
 *  staged reply is abandoned and input is un-gated. Bounds how long a lost
 *  reply can hold the input slot; the host's relay round-trip times out too.
 *  Raised 3 -> 8 (2026-07-03): HW mem32 diag proved every rapid-read TRUNC is a
 *  give-up here (a reply frag unACKed after the retries -> whole chain dropped);
 *  the retry cadence (~tens of ms) leaves ample room under the ~1.5 s host
 *  timeout, and the extra owner-slot attempts recover transient dongle-RX misses. */
#define REMAPPR_LINK_CTRL_RETRY_MAX         8U
/** §9.2 relay reply FRAG chain: sealed reply frames staged BEHIND the in-flight
 *  ctrl_pend head, streamed one-per-owner-slot as each ACKs (a large read like
 *  GET_KEY_LAYOUT fragments into several frames the node bursts back in ONE host
 *  round-trip instead of N). Depth bounds the largest single-dispatch reply:
 *  16 * (REMAPPR_RADIO_CTRL_MAX - FRAG_HDR) ≈ 880 B of inner payload, well over one
 *  board's key matrix; an even bigger reply just re-issues the host read at the
 *  next start offset (the host loops start += count). Sized to hold two full
 *  relayed-read replies so a split-tier SEND_CTRL credit window can cover a
 *  back-to-back burst without the main MCU stalling mid-chain (radio_link_spi.c). */
#define REMAPPR_LINK_CTRL_FIFO_DEPTH        16U
/** §15 keyboard state FIFO: full keyboard states waiting behind the one on the
 *  air until that one is delivered (HW-ACKed) or has used its k sends. Without
 *  it, a state that changed again before its first owner slot was overwritten
 *  and never sent: the press of an instant tap (mod-tap, macro step, a follower
 *  tap relayed by the coordinator), or keys typed while a §6 relay reply holds
 *  the input path. A full queue folds the newest arrival into its last entry. */
#define REMAPPR_LINK_KBD_QUEUE_DEPTH        8U
/** §17 session liveness: consecutive beacons, each within
 *  REMAPPR_RADIO_ACK_HOLD_PERIODS of a HW-ACKed uplink, without our ACK bit
 *  before the node resumes its session: the dongle's radio takes our frames but
 *  no session does (it dropped ours on the abuse limit). The bit lapses
 *  ACK_HOLD beacons after the last accepted frame, then about this many beacon
 *  periods more. */
#define REMAPPR_LINK_SESSION_MISS_MAX       6U
/** §15 mouse delivery: re-sends of an unACKed mouse frame before its motion is
 *  given up. Each goes out in the next mouse slot (they are dense), on top of
 *  the PHY's own retransmits, so a frame is only lost when every try misses. */
#define REMAPPR_LINK_MOUSE_RETRY_MAX        3U
/** §6 relay control-grace: after a CTRL downlink is received (a relayed request
 *  the node is about to answer) the beacon-loss flap is held off for this long,
 *  so the whole request->process->stage->TX->ACK round-trip runs in one LINKED
 *  window even when the node is beacon-deaf across its own reply burst. A CTRL
 *  downlink proves the dongle is alive on-channel, so this only EXTENDS a proven
 *  window; it is bounded (a dead dongle sends no more downlinks, so the grace
 *  lapses and beacon-loss trips as normal). Sized to outlast the SLOWEST verb the
 *  node runs before it can stage its reply: WRITE_CONFIG_BEGIN erases a whole
 *  config slot, and nRF5x NVMC erase STALLS THE CPU — a 32 KB slot is ~0.5-0.7 s
 *  during which the radio services no beacons at all. A shorter grace lapses
 *  mid-erase and the link flaps out from under the reply (the §6.3 sealed-relay
 *  ERR_STATE hunted across M12: the erase, not RF, was the killer). 1.5 s covers
 *  a 32 KB erase with margin; commit is an A/B pointer swap, so it stays fast. */
#define REMAPPR_LINK_CTRL_GRACE_US_DEFAULT  1500000U
/** Resume back-off: after this many consecutive session-resume re-sends go
 *  unanswered WHILE synced (beacons heard but the dongle never completes our
 *  resume — it forgot us while we were away, or it is another dongle), the node
 *  keeps its bond and retries only every REMAPPR_LINK_RESUME_SLOW_US. A bond
 *  changes only when the user pairs by hand (or a sealed dongle REVOKE); the
 *  node never forgets its dongle on its own. */
#define REMAPPR_LINK_RESUME_BACKOFF_DEFAULT 32U
/** Resume retry period once backed off (saves the battery, still recovers). */
#define REMAPPR_LINK_RESUME_SLOW_US         1000000U
/** Drift learning window: beacon arrival jitter over it stays ~ppm-small. */
#define REMAPPR_LINK_DRIFT_WINDOW_US        10000000U
/** A measured drift past this is a clock jump (dongle reboot / epoch re-zero),
 *  not drift: the window starts over. */
#define REMAPPR_LINK_DRIFT_MAX_PPB          200000
/** next_wakeup while asleep: nothing is due; an input event wakes the link. */
#define REMAPPR_LINK_ASLEEP_POLL_US         0x40000000U
/*
 * §15 cold-scan dwell while unsynced: hold each candidate channel for at least
 * one full §16 hop cycle (REMAPPR_RADIO_HOP_MAX channels x
 * REMAPPR_RADIO_HOP_PERIODS periods) plus one dwell of margin.
 *
 * The dongle decimates its beacon to ONCE per HOP_PERIODS-period dwell (it TXes
 * at the dwell's first period, then just holds the channel in PRX), so any
 * given channel carries a beacon only once per full hop cycle. A short dwell
 * almost never overlaps that brief per-channel instant, so a factory-new device
 * sweeps the band forever without ever hearing the hopping dongle (HW-confirmed:
 * a 2-period / 16 ms dwell never rendezvouses against the ~512 ms hop cycle).
 * Holding each channel for a full cycle GUARANTEES the dongle hops onto it and
 * beacons while we are still listening.
 */
#define REMAPPR_LINK_SCAN_DWELL_PERIODS \
	((REMAPPR_RADIO_HOP_MAX + 1U) * REMAPPR_RADIO_HOP_PERIODS)
/** Consumer/system full-state repeat default (mirrors kbd k, §15). */
#define REMAPPR_LINK_INPUT_REPEATS_DEFAULT  3U

struct remappr_link_config {
	uint8_t  device_type;          /**< enum remappr_radio_device_type */
	/** §5 topology role sent in the v3 PAIR_REQ (low byte of enum
	 *  remappr_node_role) so the dongle knows which node is the master. The glue
	 *  seeds it from the resolved role (a fresh node is its own STANDALONE_MAIN);
	 *  0 = unknown. A live node-bus handover (P7) can re-issue pairing to update. */
	uint8_t  node_role;
	/** Stable per-node identity sent in PAIR_REQ so the dongle reuses this
	 *  node's pipe on a re-pair instead of leaking a fresh one. The glue fills
	 *  it from hwinfo_get_device_id() (the radio MCU that owns the bond, §14).
	 *  All-zero = "unknown": pairing still works, the dongle just cannot reuse. */
	uint8_t  device_id[REMAPPR_PAIR_DEVICE_ID_LEN];
	uint16_t proto_min;            /**< §36 version range we speak */
	uint16_t proto_max;
	/** TDMA grid — MUST match the dongle tier (e.g. tick_us 250 on the
	 *  2 Mbps tier). Zeroed = remappr_tdma_default. */
	struct remappr_tdma_config tdma;
	/** Keyboard TX policy (zeroed members = §15 defaults). */
	struct remappr_kbd_tx_config kbd_tx;
	uint32_t beacon_loss_us;       /**< 0 = default */
	uint32_t ctrl_grace_us;        /**< §6 relay flap-hold after a CTRL RX; 0 = default */
	/** Link speed plan S2: uplink at least this often while a relayed exchange
	 *  is open, so downlinks in the dongle's ACK payloads go out at once.
	 *  0 = no polling (keepalive only). */
	uint32_t poll_us;
	/** Keep polling this long after the last reply frame is ACKed. */
	uint32_t poll_linger_us;
	uint8_t  retry_periods;        /**< 0 = default */
	uint8_t  input_repeats;        /**< consumer/system k, 0 = default */
	/** Consecutive unanswered session-resumes (while synced) before the node
	 *  slows its resume retries (REMAPPR_LINK_RESUME_SLOW_US). 0 = default. */
	uint16_t resume_backoff_after;
	/** Channels to scan after the remembered ones (a board's
	 *  `remappr,radio-config` channel-seed). NULL = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT.
	 *  At most REMAPPR_LINK_SEED_MAX are used. */
	const uint8_t *chan_seed;
	uint8_t  chan_seed_count;
};

/* ---- link state --------------------------------------------------------------- */

struct remappr_link {
	struct remappr_link_config cfg;
	enum remappr_link_state state;

	/* Pairing/session machinery (§17). */
	bool want_pair;
	struct remappr_pair_dev pair;
	struct remappr_session session;
	struct remappr_link_bond bond;
	bool bonded;

	/* Beacon sync (§15/§16). */
	bool     synced;
	uint32_t epoch_offset;         /**< epoch = local + offset */
	uint32_t last_beacon_us;       /**< local time of last beacon */
	uint32_t sync_lost_us;         /**< local time a LINKED link lost sync */
	bool     fast_resume;          /**< that loss may resume on the session */
	uint32_t beacon_epoch;         /**< epoch_us the last beacon carried —
					*   beacon-window (hop) boundaries are
					*   anchored here, NOT at epoch zero */
	uint8_t  map[REMAPPR_RADIO_HOP_MAX];
	uint8_t  map_count;
	uint8_t  map_gen;
	uint8_t  listen_last;          /**< last listen channel emitted */
	bool     listen_any;

	/* Unsynced channel scan: scan_list first (remembered map, known channels,
	 * seed — no repeats), then the rest of the band. scan_pos runs over
	 * [0, scan_list_count + REMAPPR_RADIO_CHANNEL_MAX + 1). */
	struct remappr_link_chanmem mem;
	uint8_t  scan_list[REMAPPR_RADIO_HOP_MAX + REMAPPR_LINK_KNOWN_MAX +
			   REMAPPR_LINK_SEED_MAX];
	uint8_t  scan_list_count;
	uint32_t scan_listed[(REMAPPR_RADIO_CHANNEL_MAX / 32U) + 1U];
	uint8_t  scan_pos;
	uint32_t scan_until_us;
	bool     scan_active;

	/* Pending handshake frame (contention slot, §15). */
	uint8_t  pend[REMAPPR_RADIO_HDR_LEN + REMAPPR_RADIO_PAIR_MAX];
	uint8_t  pend_len;
	uint8_t  pend_pipe;
	uint32_t pend_sent_us;
	bool     pend_sent;

	/* Pending §6 relay CTRL reply (§15). Sealed ONCE by remappr_link_send_ctrl,
	 * then TXed from remappr_link_service in the input-owner slot — so the
	 * dongle is listening and HW-ACKs it, and that ACK refreshes beacon
	 * supervision (remappr_link_tx_acked). An off-slot send instead deafens a
	 * beacon window without being heard, starving supervision until the link
	 * flaps (the relayed-control HW symptom). Retried like the handshake pend;
	 * input is held while one is in flight so the ACK that retires it is
	 * unambiguously ours. */
	uint8_t  ctrl_pend[REMAPPR_RADIO_PKT_MAX];
	uint8_t  ctrl_pend_len;
	uint8_t  ctrl_pend_pipe;
	uint32_t ctrl_pend_sent_us;
	uint32_t ctrl_pend_first_us; /* first send of the in-flight frame */
	bool     ctrl_pend_sent;
	/* ctrl_pend was this pass's uplink: a TX failure the radio reports is its. */
	bool     ctrl_in_flight;
	uint8_t  ctrl_pend_retries;
	/* A reply owed a retry let a changed input state take the last slot; the
	 * next one is the reply's (see reply_yields in link_tx.c). */
	bool     ctrl_yielded;
	/* S2 poll window: open from a relayed request until poll_until_us, held
	 * open while a reply is staged; kbd_tx.poll_us is set while it is. */
	bool     polling;
	uint32_t poll_until_us;
	/* The last TX asked the radio to stay transmitting (out.tx_hold): it hears
	 * no beacon until the next listen. */
	bool     ptx_held;
	/* §9.2 FRAG tail: sealed reply frames waiting to be promoted into ctrl_pend
	 * as each in-flight frame ACKs (ring; ctrl_pend is the head/frame-in-flight,
	 * these are the 1..N behind it). remappr_link_send_ctrl seals a fragment into
	 * ctrl_pend if the head is free, else appends here; remappr_link_tx_acked
	 * promotes the next on each ACK. Cleared wholesale with the head on a LINKED
	 * exit or a superseding inbound request (rl_ctrl_clear). */
	struct remappr_link_ctrl_qframe {
		uint8_t frame[REMAPPR_RADIO_PKT_MAX];
		uint8_t len;
	} ctrl_q[REMAPPR_LINK_CTRL_FIFO_DEPTH];
	uint8_t  ctrl_q_head;  /* index of the next frame to promote */
	uint8_t  ctrl_q_count; /* frames staged behind ctrl_pend */
	/* Local time of the last §6 CTRL activity (a decrypted downlink request or a
	 * staged reply). Beacon supervision is held off for cfg.ctrl_grace_us past it
	 * so a relayed request->reply round-trip completes in one LINKED window even
	 * across the node's own-TX-deaf reply burst (0 = no CTRL seen yet). */
	uint32_t last_ctrl_us;

	/* Consecutive unanswered session-resumes while synced. Reset on LINKED;
	 * past cfg.resume_backoff_after the resume retries slow down. */
	uint16_t resume_fail;
	/* Power SLEEP (remappr_link_sleep): radio off, nothing scheduled; the
	 * session, hop map and epoch offset stay for an instant wake. */
	bool asleep;
	/* Clock drift vs the dongle, learnt from beacons over windows of
	 * REMAPPR_LINK_DRIFT_WINDOW_US, so a wake predicts the dwell channel after
	 * minutes asleep. drift_ppb = epoch-offset change per local second, ppb. */
	uint32_t drift_anchor_off;
	uint32_t drift_anchor_us;
	int32_t  drift_ppb;
	bool     drift_anchor_set;
	bool     drift_valid;
	/* After a wake: 1..3 while the first uplinks go unACKed, trying the
	 * neighbouring dwells (+1, -1) before giving up; 0 = not probing. */
	uint8_t  wake_probe;
	/* §17 session liveness (REMAPPR_LINK_SESSION_MISS_MAX): dongle-epoch time
	 * of the last HW-ACKed uplink (valid while uplink_acked), and beacons in a
	 * row whose window held one but whose ACK bit for us was clear. */
	uint32_t uplink_acked_epoch;
	bool     uplink_acked;
	uint8_t  session_miss;

	/* Input state (§15 TX policy). kbd is the keyboard state on the air; newer
	 * states wait in kbd_q (ring, REMAPPR_LINK_KBD_QUEUE_DEPTH) until kbd is
	 * delivered or used its sends. kbd_acked: a HW ACK proved kbd reached the
	 * dongle. kbd_in_flight: this service pass's uplink carried kbd, so the
	 * glue's ACK verdict that follows belongs to it. */
	uint8_t  kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t  kbd_q[REMAPPR_LINK_KBD_QUEUE_DEPTH][REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t  kbd_q_head;
	uint8_t  kbd_q_count;
	bool     kbd_acked;
	bool     kbd_in_flight;
	struct remappr_kbd_tx kbd_tx;
	struct remappr_radio_mouse mouse_acc;
	bool     mouse_pending;
	/* Buttons in the last mouse frame sent, and a button state owed after the
	 * pending frame: a press and its release between two sends must both reach
	 * the host, so the frame keeps the unsent press and the release follows. */
	uint8_t  mouse_sent_buttons;
	uint8_t  mouse_next_buttons;
	bool     mouse_next_owed;
	/* §15 mouse delivery. Deltas are relative: a frame lost on air loses its
	 * motion, and adding its deltas back would double them whenever only the
	 * ACK was lost. So the sealed frame is kept until its ACK verdict, and an
	 * unACKed one goes out again verbatim (same counter) as the very next
	 * input frame; the dongle's session drops an exact repeat as a duplicate.
	 * Nothing else is sealed while a re-send is owed, which keeps the counter
	 * order the dongle expects. mouse_in_flight: this service pass's uplink
	 * carried mouse_frame, so the ACK verdict that follows belongs to it. */
	uint8_t  mouse_frame[REMAPPR_RADIO_HDR_LEN + REMAPPR_RADIO_MOUSE_PAYLOAD +
			     REMAPPR_RADIO_MIC_INPUT];
	uint8_t  mouse_frame_len;
	uint8_t  mouse_retries;
	bool     mouse_in_flight;
	bool     mouse_resend;
	/* Gamepad state (input-layout plan §7). Full state like kbd, so nothing
	 * is kept sealed: gamepad is the newest state (neutral from init), and
	 * while gamepad_unacked every owner slot seals and sends it afresh until
	 * a HW ACK proves it reached the dongle. Never given up while LINKED: a
	 * stick let go must not stay deflected on the host. gamepad_in_flight:
	 * this pass's uplink carried the newest state, so the ACK verdict that
	 * follows retires it; a newer input clears it. */
	uint8_t  gamepad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];
	bool     gamepad_unacked;
	bool     gamepad_in_flight;
	/* KBD_EXT (usages 0x78..0xA7): kbd_ext is the state on the air, owed
	 * until an ACKed frame carries it; newer states wait in kbd_ext_q (ring,
	 * REMAPPR_LINK_KBD_QUEUE_DEPTH) like kbd_q, so the press of an instant
	 * tap is not overwritten by its release before it leaves. */
	uint8_t  kbd_ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD];
	uint8_t  kbd_ext_q[REMAPPR_LINK_KBD_QUEUE_DEPTH][REMAPPR_RADIO_KBD_EXT_PAYLOAD];
	uint8_t  kbd_ext_q_head;
	uint8_t  kbd_ext_q_count;
	bool     kbd_ext_unacked;
	bool     kbd_ext_in_flight;
	uint16_t consumer;
	uint8_t  consumer_reps;
	uint8_t  system;
	uint8_t  system_reps;

	/* §16 adaptive hop map: the RF channel our last uplink went unACKed on
	 * (0 = nothing to report). Set by remappr_link_note_tx_fail() from the
	 * glue's TX-fail path; drained as a REMAPPR_RADIO_REPORT_CHAN_FAIL uplink
	 * in the next free owner slot so the dongle can swap the bad channel out
	 * of the shared map. Fire-and-forget — a lost report just recurs. */
	uint8_t  chan_fail_pending;

	/* §5 live role: the election-role byte owed to the dongle (0 = nothing
	 * pending — a real role always carries a MAIN/FOLLOWER bit). Armed by
	 * remappr_link_set_role(); drained as a REMAPPR_RADIO_REPORT_ROLE uplink
	 * in the next free owner slot. Full-state — a lost report is repaired by
	 * the next change. */
	uint8_t  role_pending;

	/* §5.9 battery: the state-of-charge byte owed to the dongle. 0 is a
	 * legitimate charge level, so the pending flag is separate rather than a
	 * zero sentinel (unlike role/chan_fail above). Armed by
	 * remappr_link_set_battery(); drained as a REMAPPR_RADIO_REPORT_BATTERY
	 * uplink in the next free owner slot. Full-state — a lost report is
	 * repaired by the next change. */
	uint8_t  battery_soc;
	uint8_t  battery_flags; /* REMAPPR_BATTERY_FLAG_*, sent after the charge */
	bool     battery_pending;

	/* §20 error counters (GET_ERROR_COUNTERS observability): lifetime since
	 * boot, free-running (wrap at 65535 — a host diffs successive reads).
	 * tx_chan_fail counts on-link unACKed uplinks (every accepted
	 * remappr_link_note_tx_fail report); resync counts LINKED sessions torn
	 * back to SEARCHING (beacon loss / revoke / rekey); mic_fail counts every
	 * sealed downlink that failed authentication. (session.mic_fail_count is
	 * the §17 abuse limiter's per-window count — it restarts every window and
	 * on every session reset, so it is not this statistic.) */
	uint32_t stat_mic_fail;
	uint16_t stat_tx_chan_fail;
	uint16_t stat_resync;
	/* Relay outcomes (relay_stats.h), same lifetime and wrap. The core counts
	 * the RX and TX outcomes; the queue ones stay 0 here (the glue owns them). */
	uint16_t stat_relay[REMAPPR_RELAY_STAT_COUNT];
};

/* ==========================================================================
 * Lifecycle
 * ========================================================================== */

/**
 * Initialize. @p bond restores a persisted pairing (NULL = factory-new).
 * @p link must be zero-initialized (PSA handle hygiene, radio_crypto.h).
 * @return REMAPPR_RP_OK or negative remappr_radio_proto_err.
 */
int remappr_link_init(struct remappr_link *link,
		      const struct remappr_link_config *cfg,
		      const struct remappr_link_bond *bond);

/** Tear down the session/pairing (zeroizes secrets). The bond is the
 *  glue's to keep — re-init restores it. */
void remappr_link_reset(struct remappr_link *link);

/** Current state (for LEDs/logs after REMAPPR_LINK_ACT_STATE). */
enum remappr_link_state remappr_link_state_get(const struct remappr_link *link);

/**
 * This node's own RUCP §6 short relay address, learned at pairing (== the
 * dongle-assigned pipe for a direct bond) and persisted in the bond. Used to
 * AEAD-bind our identity in the §19 control handshake transcript (#4). @return
 * the short-id, or 0 if unbonded / unassigned.
 */
uint16_t remappr_link_self_short_id(const struct remappr_link *link);

/* ==========================================================================
 * Pairing window (§17 — the glue's button policy arms it)
 * ========================================================================== */

/**
 * Arm/disarm pairing (UNPAIRED only): while armed, a beacon with the
 * PAIR_OPEN flag starts the TOFU handshake. Disarming aborts a half-done
 * exchange. @return REMAPPR_RP_OK or REMAPPR_RP_EINVAL (already bonded).
 */
int remappr_link_pair_start(struct remappr_link *link, bool arm);

/**
 * Forget the current bond and return to UNPAIRED, re-armed for a fresh pair —
 * the "re-pair to a new dongle" primitive (P1). Scrubs the session/pairing
 * crypto material (no stale keys linger), wipes the in-RAM bond, and re-arms
 * want_pair so the next PAIR_OPEN beacon starts a fresh TOFU handshake instead
 * of resuming the dead session. Pure: touches only @p link (the glue deletes
 * the persisted bond on its side). No-op (returns REMAPPR_RP_OK) when already
 * UNPAIRED. @return REMAPPR_RP_OK or a negative err.
 */
int remappr_link_unpair(struct remappr_link *link);

/**
 * Power SLEEP: stop everything (no beacon listening, keepalive or retries) but
 * keep the session, hop map, epoch offset and bond in RAM, so a wake needs no
 * search and no handshake. The glue turns the PHY off. Idempotent.
 */
void remappr_link_sleep(struct remappr_link *link);

/**
 * Wake from remappr_link_sleep at @p now_us: supervision restarts from now (the
 * dongle's beacons were not heard while asleep, by design), and the receiver
 * is retuned to the dwell channel the kept epoch predicts. Input queued right
 * after goes out in the next owner slot on that channel. No-op when awake.
 * @return action bits (LISTEN) for the glue.
 */
int remappr_link_wake(struct remappr_link *link, uint32_t now_us,
		      struct remappr_link_out *out);

/** True between remappr_link_sleep and remappr_link_wake. */
bool remappr_link_asleep(const struct remappr_link *link);

/**
 * Restore the channels a bonded node remembered (call after remappr_link_init
 * with the bond). The next channel hunt tries them first.
 */
void remappr_link_set_chanmem(struct remappr_link *link,
			      const struct remappr_link_chanmem *mem);

/** The channels this node remembers now (persist on ACT_CHMEM_STORE). */
const struct remappr_link_chanmem *remappr_link_chanmem(const struct remappr_link *link);

/**
 * Change the link's user-tunable timing at runtime (device-config plan, step 2;
 * a config's TBL_RADIO): the idle keepalive period, the beacon-loss
 * supervision horizon and the sends per input change (keyboard state and
 * consumer/system alike). A 0 restores that knob's default, exactly as
 * remappr_link_init() fills a zeroed config. Takes effect at once: keepalive
 * and supervision read the config live, a new repeat count applies from the
 * next input change. Pure: touches only @p link.
 */
void remappr_link_set_tuning(struct remappr_link *link, uint32_t keepalive_us,
			     uint32_t beacon_loss_us, uint8_t repeats);

/**
 * Set the S2 poll window (link speed plan): while a relayed exchange is open
 * the node uplinks every @p poll_us (0 = never polls), from the request until
 * @p linger_us after its last reply frame is ACKed. Applies from the next
 * request. Pure: touches only @p link.
 */
void remappr_link_set_poll(struct remappr_link *link, uint32_t poll_us, uint32_t linger_us);

/* ==========================================================================
 * RX / time
 * ========================================================================== */

/**
 * Feed one received frame (a beacon or a dongle->device handshake frame —
 * everything the device ever hears). Updates the sync anchor and the
 * handshake FSMs; fills @p out per the returned action bits.
 * @return action bitmask (>= 0) or a negative err for malformed input.
 */
int remappr_link_rx(struct remappr_link *link, const uint8_t *data, size_t len,
		    uint32_t now_us, struct remappr_link_out *out);

/**
 * Seal an outbound control reply toward the dongle (RUCP §6 relay reply leg):
 * @p frame is a verbatim 0xE2 RUCP response frame (<= REMAPPR_RADIO_CTRL_MAX
 * bytes), the answer to a frame just delivered via REMAPPR_LINK_ACT_CTRL_RX.
 * Builds a CTRL report, seals it with the live session (role = DEVICE; the
 * dongle opens it with peer = DONGLE), and STAGES it as the pending §6 relay
 * reply. remappr_link_service then TXes it in the input-owner slot — where the
 * dongle is listening and HW-ACKs it (the ACK holds beacon supervision, §15);
 * an off-slot send would deafen the beacon and flap the link. Requires a
 * session (LINKED). While a frame is already in flight, further §9.2 FRAG
 * frames are sealed in order into the REMAPPR_LINK_CTRL_FIFO_DEPTH ring behind
 * it; @p out is untouched on success (the service loop owns the TX).
 * @return REMAPPR_RP_OK (staged), or a negative err (no session / oversize /
 * crypto / REMAPPR_RP_ENOSPC when the FRAG ring is full).
 */
int remappr_link_send_ctrl(struct remappr_link *link, const uint8_t *frame,
			   size_t len, uint32_t now_us,
			   struct remappr_link_out *out);

/**
 * Report that a bonded-pipe uplink was HW-ACKed by the dongle at @p now_us: the
 * dongle's PRX heard us this instant, the same reachability fact a beacon
 * carries. Refreshes beacon supervision (§15) so a burst of own-TX — each a
 * full ESB PTX<->PRX flip that deafens our PRX to the dongle's beacons — cannot
 * trip beacon-loss while the link is healthy. Gated on LINKED+synced: it only
 * EXTENDS an already-live supervision window, never fabricates sync; a dead
 * dongle never ACKs, so loss still trips at the unchanged beacon_loss_us
 * deadline. No actions emitted; a no-op for a NULL or non-LINKED link.
 */
void remappr_link_tx_acked(struct remappr_link *link, uint32_t now_us);

/**
 * Report that a bonded-pipe uplink on @p channel exhausted its ESB retransmits
 * without an ACK (the dongle's PRX never heard it — a §16 channel-quality miss,
 * typically Wi-Fi interference on that RF channel). The node queues @p channel
 * for a REMAPPR_RADIO_REPORT_CHAN_FAIL uplink so the dongle — the sole owner of
 * the shared hop map — can record the fail and swap the channel out. Only the
 * PTX can observe an uplink loss, hence this node->dongle path. No-op unless
 * LINKED+synced (an off-link "fail" is just the normal deaf window, not RF);
 * fire-and-forget (a lost report recurs). Counterpart to remappr_link_tx_acked.
 * If the uplink was a mouse frame, it is also owed a re-send while LINKED
 * (see mouse_frame).
 */
void remappr_link_note_tx_fail(struct remappr_link *link, uint8_t channel);

/**
 * Update this node's §5 election-role byte (enum remappr_node_role low byte)
 * after a live node-bus election/handover. Refreshes cfg.node_role (so a future
 * re-pair seeds the new value) and queues a REMAPPR_RADIO_REPORT_ROLE uplink
 * for the next free owner slot so the dongle's roster tracks the change now
 * (remappr_hub_node_set_role). Full-state + idempotent: setting the same role
 * twice queues nothing new. 0 (IDLE) is ignored — a real role always carries a
 * MAIN/FOLLOWER bit.
 */
void remappr_link_set_role(struct remappr_link *link, uint8_t role);

/**
 * Report this node's battery state-of-charge (@p soc_percent 0..100, or
 * REMAPPR_BATTERY_SOC_UNKNOWN) and its REMAPPR_BATTERY_FLAG_* @p flags
 * (charging) to the dongle: queues a
 * REMAPPR_RADIO_REPORT_BATTERY uplink for the next free owner slot, which fills
 * the §5.9 node directory (remappr_hub_node_set_battery) that LIST_NODES /
 * GET_NODE_INFO already carry. Values above 100 other than the UNKNOWN sentinel
 * are rejected, so a bad sensor read cannot put nonsense on the wire.
 *
 * Full-state, and deliberately NOT deduplicated against history: re-reporting
 * an unchanged charge re-arms the uplink, so a periodic caller repairs a dongle
 * that restarted and forgot. Only a value already QUEUED is skipped, so a
 * caller in a tight loop cannot queue the same byte twice.
 */
void remappr_link_set_battery(struct remappr_link *link, uint8_t soc_percent,
			      uint8_t flags);

/**
 * Advance time and emit due work: at most ONE transmission (the §15 slot
 * discipline — handshake frames in the contention slot, input frames in our
 * class slot), plus listen-channel/scan/supervision bookkeeping. Call at the
 * time remappr_link_next_wakeup() returned (or any time).
 * @return action bitmask (>= 0) or negative err.
 */
int remappr_link_service(struct remappr_link *link, uint32_t now_us,
			 struct remappr_link_out *out);

/**
 * Local time of the next instant service() would have something to do:
 * the next owned slot with data pending, the next beacon listen, a scan
 * dwell boundary or the beacon-loss deadline.
 * @return REMAPPR_RP_OK with the time in @p at_us, or negative err.
 */
int remappr_link_next_wakeup(const struct remappr_link *link, uint32_t now_us,
			     uint32_t *at_us);

/* ==========================================================================
 * Input (device -> dongle, §15 TX policy)
 * ========================================================================== */

/** New settled keyboard state (16-byte NKRO buffer from lib/hid_report):
 *  arms the k-repeat policy. No-op when identical to the newest state held.
 *  While linked, a state arriving before the one on the air was delivered (or
 *  used its k sends) is queued behind it, so every state is sent in order. */
int remappr_link_input_kbd(struct remappr_link *link,
			   const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD]);

/** Mouse movement/buttons: deltas accumulate (saturating) until the next
 *  owned slot flushes them into one frame; buttons/wheel ride along. The frame
 *  is kept until ACKed and re-sent unchanged on a miss (see mouse_frame). */
int remappr_link_input_mouse(struct remappr_link *link,
			     const struct remappr_radio_mouse *m);

/** Gamepad state (the joystick's 17-byte USB report, verbatim): sent in the
 *  next owned slot and re-sent, newest first, until the dongle ACKs it. No-op
 *  when identical to the newest state held. After a link loss a state off
 *  neutral is sent again once linked (the dongle put it back to neutral). */
/** Queue the newest KBD_EXT state (usages 0x78..0xA7, NKRO bitmap bytes
 *  15..20). Sent until ACKed; an unchanged state is a no-op. */
int remappr_link_input_kbd_ext(struct remappr_link *link,
			       const uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD]);

int remappr_link_input_gamepad(struct remappr_link *link,
			       const uint8_t report[REMAPPR_RADIO_GAMEPAD_PAYLOAD]);

/** Consumer-control usage (full-state, 0 = release): sent k times. */
int remappr_link_input_consumer(struct remappr_link *link, uint16_t usage);

/** System-control usage (full-state, 0 = release): sent k times. */
int remappr_link_input_system(struct remappr_link *link, uint8_t usage);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RADIO_LINK_H_ */
