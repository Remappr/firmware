/*
 * Remappr 2.4 GHz pairing + session crypto (architecture plan §17). PSA
 * Crypto API backed (CRACEN-accelerated on nRF54L, mbedTLS software
 * elsewhere — including native_sim, where this is unit-tested), no kernel
 * dependency, injected time.
 *
 * Layering: lib/radio_proto lays out packets and zeroes the MIC; THIS layer
 * fills it. remappr_session_seal()/open() sit between the radio_link glue
 * and the radio: seal encrypts a built packet's payload in place and stamps
 * seq with the session counter's low byte; open reconstructs the counter,
 * decrypts, and enforces replay/abuse policy.
 *
 *   pairing (pipe 0, §17):  X25519 ECDH + HKDF-SHA256 -> 16-byte LTK.
 *                           Button-press TOFU; the RSSI proximity gate and
 *                           the 30 s window are glue policy, not here.
 *   session (every boot):   fresh random salts both ways, per-class keys =
 *                           HKDF(LTK, salt_dev || salt_dgl, class info) —
 *                           traffic NEVER runs under the LTK itself, and a
 *                           reboot/wake makes nonce reuse structurally
 *                           impossible (new salts -> new keys).
 *   packets:                AES-128-CCM; nonce = direction byte + 40-bit
 *                           session counter; 4-byte MIC on the input path,
 *                           16-byte on control; domain separation via
 *                           distinct HKDF info strings per class.
 *   replay:                 strictly-increasing counter, single-hop link —
 *                           receiver accepts only counter > last-seen.
 *   abuse:                  >= 10 MIC failures in 10 s -> drop the link.
 *   rekey:                  at 2^24 packets (long before the 40-bit counter
 *                           could overflow) -> re-run session establishment.
 *
 * seq-byte contract (binds §15 to §17): the packet's seq byte IS the low
 * byte of the session counter, stamped by seal — one fresh counter value
 * per TRANSMISSION. The k transmit repeats of one keyboard state are k
 * separate encryptions; the receiver's replay rule then de-duplicates them
 * for free (full-state frames make redundant delivery harmless). The
 * receiver rebuilds the full counter from its last-seen value + the seq
 * byte, so up to 255 consecutive lost packets resynchronize transparently —
 * a longer outage exceeds the §15 failsafe and ends in session resume
 * anyway.
 *
 * Key storage at rest (settings/ZMS, KMU/SAES wrapping) is target glue
 * (§17), not this layer: pairing OUTPUTS the LTK, session establishment
 * CONSUMES it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RADIO_CRYPTO_H_
#define REMAPPR_RADIO_CRYPTO_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <psa/crypto.h>

#include <remappr/radio_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- return codes --------------------------------------------------------- */

enum remappr_radio_crypto_err {
	REMAPPR_RC_OK        = 0,
	REMAPPR_RC_EINVAL    = -1, /* NULL arg or malformed field */
	REMAPPR_RC_ENOSPC    = -2, /* destination buffer too small */
	REMAPPR_RC_ESTATE    = -3, /* call out of FSM order */
	REMAPPR_RC_EVERSION  = -4, /* no common protocol version (§36) */
	REMAPPR_RC_EAUTH     = -5, /* MIC/confirm-tag verification failed */
	REMAPPR_RC_EREPLAY   = -6, /* counter not strictly increasing */
	REMAPPR_RC_ECRYPTO   = -7, /* underlying PSA operation failed */
	REMAPPR_RC_EBADOP    = -8, /* unknown pairing/session op code */
};

#define REMAPPR_RADIO_LTK_LEN 16U /**< AES-128 long-term key (§17) */

/* ==========================================================================
 * Pairing wire payloads (§17) — carried as REMAPPR_RADIO_REPORT_PAIR
 * ==========================================================================
 * Plaintext TOFU key exchange on the pairing pipe; mutual confirm tags
 * authenticate the transcript afterwards (and the OOB paths — app-relayed
 * USB or displayed numeric code — harden it to MITM-proof, §17). Session
 * resume reuses the PAIR report type on the bonded pipe: its two salts are
 * also plaintext (an attacker who forges one only breaks key agreement —
 * traffic then fails MIC and the link re-establishes; DoS-equivalent to
 * jamming).
 *
 *   PAIR_REQ     dev->dgl { op | proto_min u16 | proto_max u16 |
 *                           device_type u8 | pub_dev[32] |
 *                           device_id[6] | node_role u8 }           = 45 B
 *   PAIR_RSP     dgl->dev { op | version u16 | pipe u8 |
 *                           addr_base[4] | addr_prefix u8 |
 *                           pub_dgl[32] }                           = 41 B
 *   PAIR_CONFIRM dev->dgl { op | tag_dev[16] }                      = 17 B
 *   PAIR_DONE    dgl->dev { op | tag_dgl[16] }                      = 17 B
 *   SESSION_REQ  dev->dgl { op | salt_dev[8] }                      =  9 B
 *   SESSION_RSP  dgl->dev { op | salt_dgl[8] }                      =  9 B
 *
 * All fit REMAPPR_RADIO_PAIR_MAX (48). The device_id tail (added in REQ v2) is
 * a STABLE per-node identifier (a 6-byte tail of the node's hwinfo device id);
 * it lets the dongle recognise a re-pairing node and reuse its existing pipe
 * instead of leaking a fresh one each re-pair. It is bookkeeping, NOT a security
 * boundary — TOFU + the confirm tags still authenticate the exchange. The
 * node_role tail (added in REQ v3, §5) is the low byte of the node's
 * enum remappr_node_role election mask — the node tells the dongle whether it is
 * the cluster/standalone MAIN (master) or a follower, so DONGLE.LIST_NODES /
 * GET_MASTER can surface the topology master. Also bookkeeping, not a boundary.
 * For back-compat the dongle ALSO accepts the v2 44-byte REQ (no node_role ->
 * treated as 0 = unknown) and the pre-v2 38-byte REQ (no device_id either ->
 * id 0, never matched); the transcript hash covers the REQ verbatim at whatever
 * length arrived, so old and new nodes all verify.
 */

enum remappr_pair_op {
	REMAPPR_PAIR_OP_REQ         = 0x01,
	REMAPPR_PAIR_OP_RSP         = 0x02,
	REMAPPR_PAIR_OP_CONFIRM     = 0x03,
	REMAPPR_PAIR_OP_DONE        = 0x04,
	REMAPPR_PAIR_OP_SESSION_REQ = 0x05,
	REMAPPR_PAIR_OP_SESSION_RSP = 0x06,
};

#define REMAPPR_PAIR_PUBKEY_LEN  32U
#define REMAPPR_PAIR_TAG_LEN     16U
#define REMAPPR_PAIR_SALT_LEN    8U
#define REMAPPR_PAIR_ADDR_LEN    4U
#define REMAPPR_PAIR_DEVICE_ID_LEN 6U /**< stable per-node id tail (re-pair pipe reuse) */

#define REMAPPR_PAIR_REQ_LEN        45U /**< v3 (current): + node_role u8 (see wire layout) */
#define REMAPPR_PAIR_REQ_LEN_V2     44U /**< v2: device_id[6], no node_role — still accepted */
#define REMAPPR_PAIR_REQ_LEN_LEGACY 38U /**< pre-v2 REQ, still accepted (device_id = 0) */
/** Offset of the v3 node_role byte: after op(1) + proto(4) + device_type(1) +
 *  pub_dev(32) + device_id(6). The low byte of enum remappr_node_role. */
#define REMAPPR_PAIR_NODE_ROLE_OFF                                              \
	(6U + REMAPPR_PAIR_PUBKEY_LEN + REMAPPR_PAIR_DEVICE_ID_LEN)
#define REMAPPR_PAIR_RSP_LEN     41U
#define REMAPPR_PAIR_CONFIRM_LEN 17U
#define REMAPPR_PAIR_DONE_LEN    17U
#define REMAPPR_SESSION_REQ_LEN  9U
#define REMAPPR_SESSION_RSP_LEN  9U

/** Link parameters the dongle assigns at pairing (and the device persists
 *  with the LTK): the bonded pipe and its ESB address. */
struct remappr_pair_link {
	uint8_t pipe;                            /**< 1..7 */
	uint8_t addr_base[REMAPPR_PAIR_ADDR_LEN]; /**< ESB base address 1 */
	uint8_t addr_prefix;                      /**< per-pipe prefix byte */
};

/* ---- device-side pairing FSM ---------------------------------------------- */

enum remappr_pair_dev_state {
	REMAPPR_PAIR_DEV_IDLE = 0,
	REMAPPR_PAIR_DEV_WAIT_RSP,     /**< REQ sent, awaiting RSP */
	REMAPPR_PAIR_DEV_WAIT_DONE,    /**< CONFIRM sent, awaiting DONE */
	REMAPPR_PAIR_DEV_PAIRED,       /**< LTK valid */
	REMAPPR_PAIR_DEV_FAILED,
};

struct remappr_pair_dev {
	enum remappr_pair_dev_state state;
	psa_key_id_t ecdh_key;         /**< ephemeral X25519 private key */
	uint16_t proto_min;
	uint16_t proto_max;
	uint8_t  device_type;
	uint8_t  node_role;                   /**< low byte of our enum remappr_node_role (§5) */
	uint8_t  req[REMAPPR_PAIR_REQ_LEN];   /**< transcript material */
	uint8_t  rsp[REMAPPR_PAIR_RSP_LEN];
	uint16_t version;              /**< negotiated, valid from WAIT_DONE */
	struct remappr_pair_link link; /**< valid from WAIT_DONE */
	uint8_t  ltk[REMAPPR_RADIO_LTK_LEN]; /**< valid in PAIRED */
};

/**
 * Start pairing: generate the ephemeral X25519 keypair and serialize
 * PAIR_REQ into @p out (>= REMAPPR_PAIR_REQ_LEN). @p device_type is one of
 * enum remappr_radio_device_type; [@p proto_min, @p proto_max] is the §36
 * version range. @p device_id is the node's stable 6-byte identity (the dongle
 * uses it to reuse this node's pipe on a re-pair); NULL serializes all-zero (the
 * dongle then cannot reuse — it allocates a fresh pipe, the pre-v2 behaviour).
 * @p node_role is the low byte of this node's enum remappr_node_role election
 * mask (§5) — it tells the dongle whether this node is the cluster/standalone
 * MAIN (master) or a follower; 0 = unknown/idle.
 * @return payload length or negative err.
 */
int remappr_pair_dev_start(struct remappr_pair_dev *p, uint8_t device_type,
			   uint16_t proto_min, uint16_t proto_max,
			   const uint8_t *device_id, uint8_t node_role,
			   uint8_t *out, size_t out_cap);

/**
 * Consume PAIR_RSP: validates the negotiated version against our range,
 * runs ECDH + HKDF to the LTK, and serializes PAIR_CONFIRM into @p out
 * (>= REMAPPR_PAIR_CONFIRM_LEN). @return payload length or negative err
 * (REMAPPR_RC_EVERSION leaves the FSM FAILED — never half-pair, §36).
 */
int remappr_pair_dev_handle_rsp(struct remappr_pair_dev *p,
				const uint8_t *rsp, size_t rsp_len,
				uint8_t *out, size_t out_cap);

/**
 * Consume PAIR_DONE: verify the dongle's confirm tag (constant-time).
 * On success the FSM is PAIRED and p->ltk / p->link / p->version are the
 * bond to persist. @return REMAPPR_RC_OK or negative err.
 */
int remappr_pair_dev_handle_done(struct remappr_pair_dev *p,
				 const uint8_t *done, size_t done_len);

/** Abort/cleanup: destroys the ephemeral key, zeroizes secrets, -> IDLE. */
void remappr_pair_dev_reset(struct remappr_pair_dev *p);

/* ---- dongle-side pairing FSM ----------------------------------------------- */

enum remappr_pair_dgl_state {
	REMAPPR_PAIR_DGL_IDLE = 0,
	REMAPPR_PAIR_DGL_WAIT_CONFIRM, /**< RSP sent, awaiting CONFIRM */
	REMAPPR_PAIR_DGL_PAIRED,
	REMAPPR_PAIR_DGL_FAILED,
};

struct remappr_pair_dgl {
	enum remappr_pair_dgl_state state;
	psa_key_id_t ecdh_key;
	uint16_t proto_min;
	uint16_t proto_max;
	uint8_t  req[REMAPPR_PAIR_REQ_LEN];
	uint8_t  req_len;              /**< actual REQ length hashed: 38 (legacy), 44 (v2), 45 (v3) */
	uint8_t  rsp[REMAPPR_PAIR_RSP_LEN];
	uint16_t version;
	uint8_t  device_type;          /**< from the REQ */
	uint8_t  node_role;            /**< from a v3 REQ (low byte of enum remappr_node_role); 0 = unknown */
	uint8_t  device_id[REMAPPR_PAIR_DEVICE_ID_LEN]; /**< from a v2 REQ; all-0 = legacy/unknown */
	struct remappr_pair_link link;
	uint8_t  ltk[REMAPPR_RADIO_LTK_LEN];
};

/**
 * Consume PAIR_REQ (the pairing window is open and the glue's RSSI gate
 * passed): negotiate the version, generate our keypair, derive the LTK and
 * serialize PAIR_RSP into @p out (>= REMAPPR_PAIR_RSP_LEN). @p link is the
 * pipe/address assignment for this device. @return payload length or
 * negative err (REMAPPR_RC_EVERSION -> FAILED).
 */
int remappr_pair_dgl_handle_req(struct remappr_pair_dgl *p,
				uint16_t proto_min, uint16_t proto_max,
				const struct remappr_pair_link *link,
				const uint8_t *req, size_t req_len,
				uint8_t *out, size_t out_cap);

/**
 * Consume PAIR_CONFIRM: verify the device's tag (constant-time) and
 * serialize PAIR_DONE into @p out (>= REMAPPR_PAIR_DONE_LEN). On success
 * the FSM is PAIRED and p->ltk / p->device_type are the bond to persist.
 * @return payload length or negative err.
 */
int remappr_pair_dgl_handle_confirm(struct remappr_pair_dgl *p,
				    const uint8_t *confirm, size_t confirm_len,
				    uint8_t *out, size_t out_cap);

/** Abort/cleanup: destroys the ephemeral key, zeroizes secrets, -> IDLE. */
void remappr_pair_dgl_reset(struct remappr_pair_dgl *p);

/* ==========================================================================
 * Session (§17) — established from the LTK at every boot/wake/reset
 * ========================================================================== */

/** Traffic classes — distinct keys via HKDF domain separation. */
enum remappr_session_class {
	REMAPPR_SESSION_INPUT = 0, /**< 4-byte MIC, latency path */
	REMAPPR_SESSION_CTRL  = 1, /**< 16-byte MIC */
};

/** Endpoint role — the nonce direction bit. */
enum remappr_session_role {
	REMAPPR_SESSION_DEVICE = 0,
	REMAPPR_SESSION_DONGLE = 1,
};

/** Rekey threshold: 2^24 packets per TX counter (§17). */
#define REMAPPR_SESSION_REKEY_AT     (1UL << 24)
/** Abuse rate limit (§17): this many MIC failures … */
#define REMAPPR_SESSION_MIC_FAILS    10U
/** … within this window drops the link. */
#define REMAPPR_SESSION_MIC_WINDOW_MS 10000U
/** This many MIC failures in a row on one class, with no frame of that class
 *  opening in between, also drops the link — however slowly they come. A peer
 *  whose counter got further ahead of ours than the resync reaches (frames it
 *  sealed that we never heard, CONFIG_REMAPPR_RADIO_SESSION_RESYNC_BLOCKS) fails
 *  every frame from then on; a sparse sender, such as a relay
 *  request every few seconds, never fills the window above. Each frame counts
 *  once (a retransmitted copy of a failed frame does not). Above 4 so the
 *  frames still queued for us under the session a resume just replaced (the
 *  dongle's downlink queue holds 4) cannot trip it on their own. */
#define REMAPPR_SESSION_MIC_RUN_MAX   6U

struct remappr_session_dir_state {
	uint64_t tx_counter;       /**< next counter to use (40-bit space) */
	uint64_t rx_last;          /**< highest counter accepted (valid iff rx_any[]) */
};

/* Lifetime rule (applies to all three structs above/below): ZERO-INITIALIZE
 * before first use — the reset/start paths destroy any PSA key handle they
 * find, so a garbage handle field would destroy someone else's key.
 *
 * Field order is size-driven (one session per bonded dongle pipe): the 8-byte
 * counters lead and every byte-wide flag trails, so the struct packs to 64 B
 * instead of the 88 B a per-direction trailing bool + a 4-byte enum role cost. */
struct remappr_session {
	struct remappr_session_dir_state dir[2]; /**< by class */
	psa_key_id_t key[2];       /**< by enum remappr_session_class */
	uint32_t mic_window_start_ms;
	/* Resume handshake scratch. The dongle keeps both salts of the exchange
	 * that made the live session, so a retransmitted REQ gets the same RSP. */
	uint8_t  salt_dev[REMAPPR_PAIR_SALT_LEN];
	uint8_t  salt_dgl[REMAPPR_PAIR_SALT_LEN];
	/* Abuse rate limiting (§17): failures in the CURRENT window only — it
	 * restarts every REMAPPR_SESSION_MIC_WINDOW_MS and on every reset, so it
	 * is NOT a lifetime statistic. Saturates. */
	uint8_t  mic_fail_count;
	/* By class: MIC failures in a row (REMAPPR_SESSION_MIC_RUN_MAX), and the
	 * seq of the last one, so its retransmitted copy is not counted again. */
	uint8_t  mic_run[2];
	uint8_t  mic_run_seq[2];
	uint8_t  role;             /**< enum remappr_session_role */
	bool     established;
	bool     rx_any[2];        /**< by class: dir[].rx_last is valid */
	bool     mic_window_open;
	bool     awaiting_rsp;
};

/**
 * Device side, step 1 of the 2-packet resume: draw a fresh random salt and
 * serialize SESSION_REQ into @p out (>= REMAPPR_SESSION_REQ_LEN).
 * @return payload length or negative err.
 */
int remappr_session_dev_start(struct remappr_session *s,
			      uint8_t *out, size_t out_cap);

/**
 * Device side, step 2: consume SESSION_RSP and derive the per-class session
 * keys from @p ltk + both salts. On success the session is established with
 * zeroed counters. @return REMAPPR_RC_OK or negative err.
 */
int remappr_session_dev_complete(struct remappr_session *s,
				 const uint8_t ltk[REMAPPR_RADIO_LTK_LEN],
				 const uint8_t *rsp, size_t rsp_len);

/**
 * Dongle side (single step): consume SESSION_REQ, draw our salt, derive the
 * keys and serialize SESSION_RSP into @p out (>= REMAPPR_SESSION_RSP_LEN).
 * @return payload length or negative err.
 */
int remappr_session_dgl_handle_req(struct remappr_session *s,
				   const uint8_t ltk[REMAPPR_RADIO_LTK_LEN],
				   const uint8_t *req, size_t req_len,
				   uint8_t *out, size_t out_cap);

/**
 * Seal a built packet in place: encrypt the payload between @p view's
 * offsets, fill the MIC, and stamp pkt[1] (seq) with the low byte of this
 * transmission's counter. @p view is the output of remappr_radio_build()
 * over the PLAINTEXT payload. One counter is consumed per call — repeats
 * are separate seals. @return REMAPPR_RC_OK or negative err.
 */
int remappr_session_seal(struct remappr_session *s,
			 enum remappr_session_class cls,
			 uint8_t *pkt, size_t pkt_len,
			 const struct remappr_radio_view *view);

/**
 * Open a received packet in place: parse (caller already has @p view from
 * remappr_radio_parse()), rebuild the full counter from the seq byte,
 * verify + decrypt, and enforce the replay rule. On success the payload
 * bytes at view->payload_off are plaintext and the counter is committed.
 *
 * @p now_ms feeds the abuse rate limiter: when the return is
 * REMAPPR_RC_EAUTH and @p drop_link comes back true, the §17 limit
 * (10 MIC failures / 10 s) tripped — the glue must drop the link and
 * require session re-establishment. @p drop_link may be NULL.
 * @return REMAPPR_RC_OK, REMAPPR_RC_EREPLAY (duplicate/old — drop the
 * packet, NOT an attack signal), REMAPPR_RC_EAUTH, or negative err.
 */
int remappr_session_open(struct remappr_session *s,
			 enum remappr_session_class cls,
			 uint8_t *pkt, size_t pkt_len,
			 const struct remappr_radio_view *view,
			 uint32_t now_ms, bool *drop_link);

/** True once either TX counter crosses REMAPPR_SESSION_REKEY_AT — the glue
 *  re-runs session establishment (fresh salts, fresh keys, zeroed counters). */
bool remappr_session_needs_rekey(const struct remappr_session *s);

/** Tear down: destroy session keys, zeroize state. Safe on any state. */
void remappr_session_reset(struct remappr_session *s);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RADIO_CRYPTO_H_ */
