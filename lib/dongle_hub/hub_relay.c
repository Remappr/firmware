/*
 * Dongle hub — §6.4 relay control-session ownership + the RUCP control relay
 * (§6) and §5.9 node directory (LIST_NODES / GET_NODE_INFO / route decision).
 * Pure logic over the bonded-pipe table; the app drains out->tx to the radio
 * and moves host frames in/out — no radio/USB here. Split out of hub.c for
 * navigability; the shared pipe predicate is hub_pipe_valid() in
 * hub_internal.h. No file-scope state — everything lives in struct remappr_hub.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/battery.h> /* REMAPPR_BATTERY_FLAG_CHARGING */
#include <remappr/dongle_hub.h>
#include <remappr/role.h>
#include <remappr/node_election.h> /* enum remappr_node_role — master-bit assert */

#include <string.h>

#include "hub_internal.h"

_Static_assert(REMAPPR_NODE_UID_LEN == REMAPPR_IDENTITY_UID_MAX,
	       "a node's UID fills one identity node field");

/* The §5.9 node-record master flag / GET_MASTER resolution key on the low byte of
 * the node_role mask. Pin the header's literal mask to the real enum bits so the
 * two never drift (dongle_hub.h keeps the literal to avoid pulling node_proto.h). */
_Static_assert(REMAPPR_NODE_ROLE_MASTER_MASK ==
		       (uint8_t)(REMAPPR_ROLE_STANDALONE_MAIN | REMAPPR_ROLE_CLUSTER_MAIN),
	       "node-record master mask must match enum remappr_node_role MAIN bits");

/* ---- §6.4 relay control-session ownership (defense-in-depth) --------------- */

bool remappr_hub_frame_is_handshake(const uint8_t *req, size_t n)
{
	/* The relay only ever forwards UNIVERSAL frames: [0xE2][UCH:8][inner].
	 * A §19 handshake is a plaintext inner AUTH_BEGIN/FINISH; the two sealed
	 * universal forms put 0xE1 (not 0x60/0x61) at the inner offset, so they are
	 * excluded for free (a handshake is what establishes the seal). */
	if (req == NULL || n < 1U + REMAPPR_HUB_UCH_LEN + 1U) {
		return false;
	}
	if (req[0] != REMAPPR_HUB_UNIVERSAL_TAG ||
	    req[1] != REMAPPR_HUB_UCH_VERSION) {
		return false;
	}

	uint8_t inner = req[1U + REMAPPR_HUB_UCH_LEN];

	return inner == REMAPPR_HUB_CMD_AUTH_BEGIN ||
	       inner == REMAPPR_HUB_CMD_AUTH_FINISH;
}

/* A §6.4 relay lease is live iff a real origin owns it and now_ms has not passed
 * the deadline (wrap-safe signed compare). */
static bool ctrl_owner_live(const struct remappr_hub_pipe *pp, uint32_t now_ms)
{
	return pp->ctrl_owner != REMAPPR_ORIGIN_NONE &&
	       (int32_t)(now_ms - pp->ctrl_owner_deadline_ms) < 0;
}

bool remappr_hub_relay_handshake_blocks(const struct remappr_hub *hub,
					uint8_t pipe, uint8_t origin,
					bool is_handshake, uint32_t now_ms)
{
	if (hub == NULL || !is_handshake || !hub_pipe_valid(pipe)) {
		return false;
	}

	const struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	/* Block a handshake only when a DIFFERENT origin owns a live lease on this
	 * node — an unclaimed pipe, an expired lease, or the owner re-handshaking
	 * all pass. */
	return ctrl_owner_live(pp, now_ms) && pp->ctrl_owner != origin;
}

void remappr_hub_relay_owner_after(struct remappr_hub *hub, uint8_t pipe,
				   uint8_t origin, bool is_handshake,
				   uint32_t now_ms)
{
	if (hub == NULL || !hub_pipe_valid(pipe) || origin == REMAPPR_ORIGIN_NONE) {
		return;
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	/* A handshake from the owning/unclaimed/expired origin claims the node; a
	 * non-handshake never claims (a foreign sealed verb just fails at the node
	 * AEAD). The owner's own traffic refreshes the lease so it never lapses
	 * mid-session. */
	if (is_handshake && (!ctrl_owner_live(pp, now_ms) ||
			     pp->ctrl_owner == origin)) {
		pp->ctrl_owner = origin;
	}
	if (pp->ctrl_owner == origin) {
		pp->ctrl_owner_deadline_ms = now_ms + REMAPPR_HUB_CTRL_OWNER_TTL_MS;
	}
}

/* ==========================================================================
 * RUCP control relay (§6) — pure logic; the app drains out->tx to the radio
 * and moves host frames in/out. No radio/USB here.
 * ========================================================================== */

static uint16_t hub_rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void hub_wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

int remappr_hub_set_short_id(struct remappr_hub *hub, uint8_t pipe,
			     uint16_t short_id)
{
	if (hub == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}
	hub->pipe[pipe].short_id = short_id;
	return REMAPPR_RP_OK;
}

int remappr_hub_node_set_battery(struct remappr_hub *hub, uint8_t pipe,
				 uint8_t soc_percent, uint8_t flags)
{
	if (hub == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}
	hub->pipe[pipe].battery_soc = soc_percent;
	hub->pipe[pipe].battery_flags = flags;
	return REMAPPR_RP_OK;
}

int remappr_hub_node_set_link(struct remappr_hub *hub, uint8_t pipe,
			      uint8_t hop_count, int8_t rssi)
{
	if (hub == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}
	hub->pipe[pipe].hop_count = hop_count;
	hub->pipe[pipe].rssi = rssi;
	return REMAPPR_RP_OK;
}

int remappr_hub_node_set_role(struct remappr_hub *hub, uint8_t pipe,
			      uint8_t node_role)
{
	if (hub == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}
	hub->pipe[pipe].node_role = node_role;
	return REMAPPR_RP_OK;
}

int remappr_hub_coordinator_pipe(const struct remappr_hub *hub)
{
	if (hub == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	/* Prefer a CLUSTER_MAIN (the elected master of a real multi-node cluster)
	 * over a STANDALONE_MAIN (a single node that is trivially its own main), so
	 * a mixed roster resolves to the meaningful master. Within a class the
	 * lowest pipe wins (stable, arbitrary). */
	int standalone = REMAPPR_RP_EINVAL;

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if (!hub->pipe[p].bonded) {
			continue;
		}
		uint8_t role = hub->pipe[p].node_role;

		if ((role & (uint8_t)REMAPPR_ROLE_CLUSTER_MAIN) != 0U) {
			return (int)p;
		}
		if (standalone < 0 &&
		    (role & (uint8_t)REMAPPR_ROLE_STANDALONE_MAIN) != 0U) {
			standalone = (int)p;
		}
	}
	return standalone;
}

int remappr_hub_short_id_to_pipe(const struct remappr_hub *hub, uint16_t short_id)
{
	if (hub == NULL || short_id == 0U) {
		return REMAPPR_RP_EINVAL;
	}
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if (hub->pipe[p].bonded && hub->pipe[p].short_id == short_id) {
			return (int)p;
		}
	}
	return REMAPPR_RP_EINVAL;
}

int remappr_hub_tx_control(struct remappr_hub *hub, uint8_t pipe,
			   const uint8_t *frame, size_t frame_len,
			   struct remappr_hub_out *out)
{
	if (hub == NULL || frame == NULL || out == NULL || !hub_pipe_valid(pipe)) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	if (!pp->bonded || !pp->session_up) {
		return REMAPPR_RP_EINVAL; /* nothing to seal toward */
	}
	if (frame_len == 0U || frame_len > REMAPPR_RADIO_CTRL_MAX) {
		return REMAPPR_RP_ETOOLONG; /* §6.2 CTRL payload cap */
	}

	memset(out, 0, sizeof(*out));

	struct remappr_radio_view v;
	/* The 0xE2 frame rides verbatim as the CTRL payload — no extra header (§6.2). */
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 0, frame, frame_len,
				      out->tx, sizeof(out->tx), &v);

	if (len < 0) {
		return len;
	}
	/* Dongle session seals with direction = DONGLE automatically (role-keyed
	 * nonce); the node opens it with peer = DONGLE. */
	int rc = remappr_session_seal(&pp->session, REMAPPR_SESSION_CTRL, out->tx,
				      (size_t)len, &v);

	if (rc != REMAPPR_RC_OK) {
		return rc;
	}
	out->tx_pipe = pipe;
	out->tx_len = (uint8_t)len;
	return REMAPPR_HUB_ACT_TX;
}

int remappr_hub_revoke(struct remappr_hub *hub, uint8_t pipe,
		       struct remappr_hub_out *out)
{
	if (hub == NULL || out == NULL || !hub_pipe_valid(pipe)) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	/* Only a live session can be sealed — an offline node can't be told, and
	 * relies on its own resume-failure re-arm (§17) instead. */
	if (!pp->bonded || !pp->session_up) {
		return REMAPPR_RP_EINVAL;
	}

	memset(out, 0, sizeof(*out));

	struct remappr_radio_view v;
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_REVOKE, 0, NULL, 0,
				      out->tx, sizeof(out->tx), &v);

	if (len < 0) {
		return len;
	}
	/* Sealed (dongle direction) so a spoofed REVOKE fails the node's MIC. */
	int rc = remappr_session_seal(&pp->session, REMAPPR_SESSION_CTRL, out->tx,
				      (size_t)len, &v);

	if (rc != REMAPPR_RC_OK) {
		return rc;
	}
	out->tx_pipe = pipe;
	out->tx_len = (uint8_t)len;
	return REMAPPR_HUB_ACT_TX;
}

int remappr_hub_pending_add(struct remappr_hub *hub, uint8_t origin,
			    uint16_t target_node, uint8_t request_id,
			    uint8_t ns, uint32_t now_ms)
{
	if (hub == NULL || target_node == 0U) {
		return REMAPPR_RP_EINVAL;
	}
	if (request_id == REMAPPR_HUB_REQUEST_ID_NONE) {
		return REMAPPR_RP_OK; /* fire-and-forget: never tabled (§10) */
	}

	int free_slot = -1;

	for (size_t i = 0; i < REMAPPR_HUB_PENDING_MAX; i++) {
		struct remappr_hub_pending *e = &hub->pending[i];

		if (e->in_use && e->origin == origin &&
		    e->target_node == target_node && e->request_id == request_id) {
			/* Dedupe (a retransmit of the same request): refresh the
			 * deadline + namespace, keep the one slot. */
			e->ns = ns;
			e->deadline_ms = now_ms + REMAPPR_HUB_RELAY_TIMEOUT_MS;
			e->member_more = false;
			return REMAPPR_RP_OK;
		}
		if (!e->in_use && free_slot < 0) {
			free_slot = (int)i;
		}
	}
	if (free_slot < 0) {
		return REMAPPR_RP_ENOSPC; /* caller synthesizes a host ERR_STATE */
	}
	hub->pending[free_slot] = (struct remappr_hub_pending){
		.in_use = true,
		.origin = origin,
		.target_node = target_node,
		.request_id = request_id,
		.ns = ns,
		.deadline_ms = now_ms + REMAPPR_HUB_RELAY_TIMEOUT_MS,
	};
	return REMAPPR_RP_OK;
}

bool remappr_hub_pending_clash(const struct remappr_hub *hub, uint8_t origin,
			       uint16_t target_node, uint8_t request_id)
{
	if (hub == NULL) {
		return false;
	}
	for (size_t i = 0; i < REMAPPR_HUB_PENDING_MAX; i++) {
		const struct remappr_hub_pending *e = &hub->pending[i];

		if (e->in_use && e->origin != origin &&
		    e->target_node == target_node && e->request_id == request_id) {
			return true;
		}
	}
	return false;
}

/* A coordinator answers CLUSTER.RELAY with one reply per member reply frame, all
 * on the host's request_id (§7.4): a fragmented member reply is several relay
 * replies. True when this relay reply's member frame says more follow, read from
 * the frame that opens the reply (tag | UCH | response header | member frame).
 * A sealed body does not parse and reads as false. */
#define HUB_NS_CLUSTER      0x0CU /* REMAPPR_NS_CLUSTER (control.h) */
#define HUB_CLUSTER_RELAY   0x07U /* REMAPPR_CLUSTER_RELAY (cluster_ns.h) */
#define HUB_RESP_HDR_LEN    6U    /* cmd | seq | status | 0 | u16 len */
#define HUB_MEMBER_AT       (1U + REMAPPR_HUB_UCH_LEN + HUB_RESP_HDR_LEN)

static bool member_frame_more(const uint8_t *frame, size_t len)
{
	const uint8_t *hdr = &frame[1U + REMAPPR_HUB_UCH_LEN];
	const uint8_t *m = &frame[HUB_MEMBER_AT];

	return len > HUB_MEMBER_AT + REMAPPR_HUB_F_FLAGS &&
	       frame[REMAPPR_HUB_F_NS] == HUB_NS_CLUSTER && hdr[0] == HUB_CLUSTER_RELAY &&
	       hdr[2] == 0U /* OK */ && m[0] == REMAPPR_HUB_UNIVERSAL_TAG &&
	       (m[REMAPPR_HUB_F_FLAGS] & REMAPPR_HUB_UCH_FLAG_FRAG_MORE) != 0U;
}

int remappr_hub_match_reply(struct remappr_hub *hub, const uint8_t *frame,
			    size_t len, uint8_t pipe, uint8_t *out_origin)
{
	if (hub == NULL || frame == NULL || !hub_pipe_valid(pipe)) {
		return REMAPPR_RP_EINVAL;
	}
	/* The reply is a 0xE2 relay frame; request_id is in the cleartext outer UCH.
	 * target_node is taken authoritatively from the pipe's short-id (where the
	 * reply physically arrived), so a reused request_id across nodes cannot
	 * collide (§6.2 step 6). */
	if (len < 1U + REMAPPR_HUB_UCH_LEN ||
	    frame[0] != REMAPPR_HUB_UNIVERSAL_TAG) {
		return REMAPPR_RP_EINVAL;
	}

	uint16_t target_node = hub->pipe[pipe].short_id;
	uint8_t request_id = frame[REMAPPR_HUB_F_REQUEST_ID];
	/* A §9.2 FRAG chain shares ONE request_id across all its frames. Keep the
	 * pending entry alive while more fragments follow (FRAG_MORE set), so EVERY
	 * frame of the chain routes home, and retire it only on the final frame (or a
	 * single-frame reply, which carries no FRAG_MORE). Retiring on the first frame
	 * — the old behavior — dropped fragments 2..N as "unsolicited": the reason a
	 * relayed multi-frame read (GET_KEY_LAYOUT) never completed over the dongle. */
	bool more = (frame[REMAPPR_HUB_F_FLAGS] &
		     REMAPPR_HUB_UCH_FLAG_FRAG_MORE) != 0U;

	if (target_node == 0U) {
		return REMAPPR_RP_EINVAL;
	}
	for (size_t i = 0; i < REMAPPR_HUB_PENDING_MAX; i++) {
		struct remappr_hub_pending *e = &hub->pending[i];

		if (e->in_use && e->target_node == target_node &&
		    e->request_id == request_id) {
			if (out_origin != NULL) {
				*out_origin = e->origin;
			}
			if (frame[REMAPPR_HUB_F_FRAG_IDX] == 0U) {
				e->member_more = member_frame_more(frame, len);
			}
			if (!more && !e->member_more) {
				e->in_use = false; /* last/only frame retires the entry */
			}
			return REMAPPR_RP_OK;
		}
	}
	return REMAPPR_RP_EINVAL; /* unsolicited / late reply: drop */
}

size_t remappr_hub_pending_expire(struct remappr_hub *hub, uint32_t now_ms,
				  struct remappr_hub_pending *expired, size_t cap)
{
	if (hub == NULL) {
		return 0;
	}

	size_t n = 0;

	for (size_t i = 0; i < REMAPPR_HUB_PENDING_MAX; i++) {
		struct remappr_hub_pending *e = &hub->pending[i];

		if (!e->in_use) {
			continue;
		}
		/* Wrap-safe: non-negative elapsed since the deadline. */
		if ((int32_t)(now_ms - e->deadline_ms) >= 0) {
			if (expired != NULL && n < cap) {
				expired[n] = *e;
			}
			e->in_use = false;
			n++;
		}
	}
	return n;
}

/* Write one §5.9 node record (REMAPPR_DONGLE_NS_NODE_REC bytes) for @p pipe. */
static int ns_write_node(const struct remappr_hub *hub, uint8_t pipe, uint8_t *p)
{
	const struct remappr_hub_pipe *pp = &hub->pipe[pipe];
	/* §5.9 flags: online = radio liveness (failsafe ROSTER view, armed by ANY
	 * rx §15), NOT the crypto session — a bonded node that is heard but has not
	 * yet resumed, or whose session was torn down, is still reachable and must
	 * read online. The roster mask, not the HID alive mask: alive trips on the
	 * ~100 ms all-keys-up horizon and ordinary RF loss flaps it ~1/s at idle —
	 * a connectivity answer needs the longer roster_live_us horizon.
	 * "secured" layers session_up on top (controllable now: the dongle can only
	 * seal CTRL toward a live, session-up node). A session_up left stale across a
	 * failsafe flap (kept by design — see teardown_pipe_session) cannot show
	 * secured, because liveness gates it. */
	bool online = (hub->failsafe.roster & (uint8_t)(1U << pipe)) != 0U;
	bool secured = online && pp->session_up;
	/* master = the node reported a MAIN election bit in its v3 PAIR_REQ (§5). A
	 * v2/legacy node carries no role, so it never reads master. */
	bool master = remappr_node_role_is_coordinator(pp->node_role);

	hub_wr16(&p[0], pp->short_id);
	/* §5.9 says personality: map the radio device type (JOYSTICK 4 would
	 * otherwise read as DONGLE 4, CONFIG_TOOL 3 as RECOVERY). */
	p[2] = (uint8_t)remappr_personality_from_device_type(pp->device_type);
	p[3] = pipe;
	p[4] = (uint8_t)((online ? REMAPPR_DONGLE_NODE_F_ONLINE : 0U) |
			 (pp->bonded ? REMAPPR_DONGLE_NODE_F_BONDED : 0U) |
			 (secured ? REMAPPR_DONGLE_NODE_F_SECURED : 0U) |
			 (master ? REMAPPR_DONGLE_NODE_F_MASTER : 0U) |
			 ((pp->battery_flags & REMAPPR_BATTERY_FLAG_CHARGING) != 0U
				  ? REMAPPR_DONGLE_NODE_F_CHARGING
				  : 0U));
	p[5] = pp->hop_count;       /* 0 = directly behind the dongle */
	p[6] = (uint8_t)pp->rssi;   /* i8 dBm, 0 = unknown */
	/* §5.9 device_id_tail: the node's stable identity from the v2 PAIR_REQ
	 * (all-zero for a legacy bond that pre-dates it). */
	memcpy(&p[7], pp->device_id, REMAPPR_PAIR_DEVICE_ID_LEN);
	p[13] = pp->battery_soc;    /* 0..100, 0xFF = unknown */
	p[14] = pp->node_role;      /* §5 election-role low byte, 0 = unknown */
	return (int)REMAPPR_DONGLE_NS_NODE_REC;
}

int remappr_dongle_ns_list_nodes(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap)
{
	if (hub == NULL || resp == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	size_t off = 0;

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if (!hub->pipe[p].bonded) {
			continue;
		}
		if (off + REMAPPR_DONGLE_NS_NODE_REC > resp_cap) {
			return REMAPPR_RP_ENOSPC;
		}
		off += (size_t)ns_write_node(hub, p, &resp[off]);
	}
	return (int)off;
}

int remappr_dongle_ns_get_node_info(const struct remappr_hub *hub,
				    uint16_t short_id, uint8_t *resp,
				    size_t resp_cap)
{
	int pipe = remappr_hub_short_id_to_pipe(hub, short_id);

	if (pipe < 0) {
		return REMAPPR_RP_EINVAL;
	}
	if (resp == NULL || resp_cap < REMAPPR_DONGLE_NS_NODE_REC) {
		return REMAPPR_RP_EINVAL;
	}
	return ns_write_node(hub, (uint8_t)pipe, resp);
}

/* online = radio liveness (the roster horizon), secured = online + session up:
 * the same two bits LIST_NODES reports (ns_write_node). */
static bool node_online(const struct remappr_hub *hub, uint8_t pipe)
{
	return (hub->failsafe.roster & (uint8_t)(1U << pipe)) != 0U;
}

int remappr_hub_uid_wanted(const struct remappr_hub *hub, uint8_t skip)
{
	if (hub == NULL) {
		return -1;
	}
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		const struct remappr_hub_pipe *pp = &hub->pipe[p];

#if REMAPPR_HUB_NODE_MEMBERS > 0
		const uint8_t ask = (uint8_t)(~hub->uid_known | hub->coord_pipes);
#else
		const uint8_t ask = (uint8_t)~hub->uid_known;
#endif

		if (pp->bonded && (ask & (uint8_t)(1U << p)) != 0U &&
		    pp->short_id != 0U && pp->session_up &&
		    node_online(hub, p) && (skip & (uint8_t)(1U << p)) == 0U) {
			return p;
		}
	}
	return -1;
}

int remappr_hub_set_node_uid(struct remappr_hub *hub, uint8_t pipe,
			     const uint8_t uid[REMAPPR_NODE_UID_LEN])
{
	if (hub == NULL || uid == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}

	memcpy(hub->node_uid[pipe], uid, REMAPPR_NODE_UID_LEN);
	/* The identity Feature report is built off the dongle thread: publish the
	 * bit only after the whole UID is in place. */
	__atomic_or_fetch(&hub->uid_known, (uint8_t)(1U << pipe), __ATOMIC_RELEASE);
	return REMAPPR_RP_OK;
}

size_t remappr_hub_identity_nodes(const struct remappr_hub *hub,
				  struct remappr_identity_node *out, size_t cap)
{
	size_t n = 0;

	if (hub == NULL || out == NULL) {
		return 0;
	}
	const uint8_t known = __atomic_load_n(&hub->uid_known, __ATOMIC_ACQUIRE);

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST && n < cap; p++) {
		const struct remappr_hub_pipe *pp = &hub->pipe[p];

		if (!pp->bonded || (known & (uint8_t)(1U << p)) == 0U) {
			continue;
		}

		const bool online = node_online(hub, p);

		memcpy(out[n].uid, hub->node_uid[p], REMAPPR_NODE_UID_LEN);
		out[n].personality =
			(uint8_t)remappr_personality_from_device_type(pp->device_type);
		out[n].short_id = pp->short_id;
		out[n].state = (uint8_t)((online ? 1U << REMAPPR_WIRE_IDN_ONLINE : 0U) |
					 (online && pp->session_up
						  ? 1U << REMAPPR_WIRE_IDN_SECURED
						  : 0U));
		n++;
	}
#if REMAPPR_HUB_NODE_MEMBERS > 0
	/* Then the members of each secured node: reachable only through it. */
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST && n < cap; p++) {
		const struct remappr_hub_pipe *pp = &hub->pipe[p];

		if (!pp->bonded || !pp->session_up || !node_online(hub, p)) {
			continue;
		}

		const uint8_t m = __atomic_load_n(&hub->node_member_n[p], __ATOMIC_ACQUIRE);

		for (uint8_t i = 0; i < m && n < cap; i++) {
			out[n++] = hub->node_members[p][i];
		}
	}
#endif
	return n;
}

#if REMAPPR_HUB_NODE_MEMBERS > 0
int remappr_hub_set_node_members(struct remappr_hub *hub, uint8_t pipe,
				 const uint8_t *block, size_t len)
{
	struct remappr_identity_node got[REMAPPR_HUB_NODE_MEMBERS + REMAPPR_IDENTITY_NODES_MAX];
	uint32_t flags;

	if (hub == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}

	const int n = remappr_identity_read_nodes(block, len, &flags, got,
						  sizeof(got) / sizeof(got[0]));

	if (n < 0) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_identity_node keep[REMAPPR_HUB_NODE_MEMBERS];
	uint8_t k = 0;

	for (int i = 0; i < n && k < REMAPPR_HUB_NODE_MEMBERS; i++) {
		if ((got[i].state & (1U << REMAPPR_WIRE_IDN_MEMBER)) != 0U) {
			keep[k++] = got[i];
		}
	}
	if ((flags & (1UL << REMAPPR_WIRE_IDF_COORDINATOR)) != 0U) {
		hub->coord_pipes |= (uint8_t)(1U << pipe);
	} else {
		hub->coord_pipes &= (uint8_t)~(1U << pipe);
	}
	/* Rewritten only on a change: the report is built on another thread, and
	 * the count goes to 0 first so it never pairs an old count with new
	 * entries. shortcut: a report built mid-rewrite may miss a member once;
	 * the host re-reads it every poll. */
	if (k == hub->node_member_n[pipe] &&
	    memcmp(keep, hub->node_members[pipe], k * sizeof(keep[0])) == 0) {
		return REMAPPR_RP_OK;
	}
	__atomic_store_n(&hub->node_member_n[pipe], 0U, __ATOMIC_RELEASE);
	memcpy(hub->node_members[pipe], keep, k * sizeof(keep[0]));
	__atomic_store_n(&hub->node_member_n[pipe], k, __ATOMIC_RELEASE);
	return REMAPPR_RP_OK;
}
#endif

#if REMAPPR_IDENTITY_NODES_MAX > 0
/* Inner response header: cmd | seq | status | reserved | u16 data_len LE. */
#define UID_RX_HDR 6U

int remappr_hub_uid_reply(struct remappr_hub_uid_rx *rx, const uint8_t *frame,
			  size_t len, uint8_t uid[REMAPPR_NODE_UID_LEN])
{
	const size_t hdr = 1U + REMAPPR_HUB_UCH_LEN;

	if (rx == NULL || frame == NULL || uid == NULL || len < hdr ||
	    frame[0] != REMAPPR_HUB_UNIVERSAL_TAG) {
		return REMAPPR_RP_EINVAL;
	}

	const uint8_t flags = frame[REMAPPR_HUB_F_FLAGS];
	const size_t chunk = len - hdr;

	if ((flags & REMAPPR_WIRE_UCH_FLAG_FRAG_FIRST) != 0U) {
		rx->len = 0U; /* a chain starts over */
	}
	if (rx->len + chunk > sizeof(rx->buf)) {
		return REMAPPR_RP_EINVAL;
	}
	memcpy(&rx->buf[rx->len], &frame[hdr], chunk);
	rx->len = (uint16_t)(rx->len + chunk);
	if ((flags & REMAPPR_HUB_UCH_FLAG_FRAG_MORE) != 0U) {
		return 0;
	}

	if (rx->len < UID_RX_HDR || rx->buf[2] != 0U /* status OK */) {
		return REMAPPR_RP_EINVAL;
	}

	const size_t dlen = (size_t)rx->buf[4] | ((size_t)rx->buf[5] << 8);

	if (UID_RX_HDR + dlen > rx->len ||
	    remappr_identity_uid(&rx->buf[UID_RX_HDR], dlen, uid) != (int)REMAPPR_NODE_UID_LEN) {
		return REMAPPR_RP_EINVAL;
	}
	return 1;
}
#endif

int remappr_dongle_ns_get_coordinator(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap)
{
	int pipe = remappr_hub_coordinator_pipe(hub);

	if (pipe < 0) {
		return REMAPPR_RP_EINVAL; /* no bonded node reports a MAIN role */
	}
	if (resp == NULL || resp_cap < REMAPPR_DONGLE_NS_NODE_REC) {
		return REMAPPR_RP_EINVAL;
	}
	return ns_write_node(hub, (uint8_t)pipe, resp);
}

int remappr_dongle_ns_link_stats(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap)
{
	if (hub == NULL || resp == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	const struct remappr_chanmap *m = &hub->chanmap;
	size_t need = REMAPPR_DONGLE_NS_LINK_STATS_HDR +
		      (size_t)m->count * REMAPPR_DONGLE_NS_CHAN_REC;

	if (resp_cap < need) {
		return REMAPPR_RP_EINVAL;
	}

	resp[0] = 1U; /* reply format version */
	resp[1] = m->count;
	resp[2] = m->map_gen;
	resp[3] = m->pool_count;
	hub_wr16(&resp[4], m->cfg.window);
	resp[6] = m->cfg.fail_pct;
	resp[7] = m->plan_active ? REMAPPR_DONGLE_NS_LINK_F_PLAN : 0U;

	uint8_t *p = &resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR];

	for (uint8_t i = 0; i < m->count; i++) {
		p[0] = m->map[i];
		p[1] = m->last_fail_pct[i];
		hub_wr16(&p[2], m->stats[i].ok);
		hub_wr16(&p[4], m->stats[i].fail);
		p += REMAPPR_DONGLE_NS_CHAN_REC;
	}
	return (int)need;
}

/* Plan per the CHANGE_CHANNELS arg; planned slots or REMAPPR_RP_EINVAL. */
static int chch_plan(struct remappr_chanmap *m, const uint8_t *arg, size_t arg_len)
{
	if (arg == NULL || arg_len < 1U) {
		return REMAPPR_RP_EINVAL;
	}
	if (arg[0] == REMAPPR_DONGLE_CHCH_MODE_BAD) {
		return remappr_chanmap_plan_bad(m);
	}
	if (arg[0] != REMAPPR_DONGLE_CHCH_MODE_LIST || arg_len < 2U ||
	    arg_len != 2U + (size_t)arg[1]) {
		return REMAPPR_RP_EINVAL;
	}
	return remappr_chanmap_plan_list(m, &arg[2], arg[1]);
}

int remappr_dongle_ns_change_channels(struct remappr_hub *hub, const uint8_t *arg,
				      size_t arg_len, uint8_t *resp, size_t resp_cap)
{
	if (hub == NULL || resp == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_chanmap *m = &hub->chanmap;
	size_t need = REMAPPR_DONGLE_NS_CHCH_HDR + m->count;

	if (resp_cap < need) {
		return REMAPPR_RP_EINVAL;
	}

	int planned = chch_plan(m, arg, arg_len);

	if (planned < 0) {
		return planned;
	}
	resp[0] = 1U; /* reply format version */
	resp[1] = (uint8_t)planned;
	resp[2] = (uint8_t)(m->map_gen + planned);
	resp[3] = m->count;
	memcpy(&resp[REMAPPR_DONGLE_NS_CHCH_HDR], planned > 0 ? m->target : m->map, m->count);
	return (int)need;
}

int remappr_dongle_ns_pipe_table(const struct remappr_hub *hub, uint8_t *resp,
				 size_t resp_cap)
{
	if (hub == NULL || resp == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	const uint8_t count =
		REMAPPR_RADIO_PIPE_LAST - REMAPPR_RADIO_PIPE_FIRST + 1U;
	const size_t need = REMAPPR_DONGLE_NS_PIPE_TABLE_HDR +
			    (size_t)count * REMAPPR_DONGLE_NS_PIPE_REC;

	if (resp_cap < need) {
		return REMAPPR_RP_EINVAL;
	}

	resp[0] = 1U; /* reply format version */
	resp[1] = count;
	resp[2] = hub->pair_window ? 1U : 0U;
	resp[3] = hub->pair_pipe; /* reserved by an in-flight pairing; 0 = none */

	uint8_t *p = &resp[REMAPPR_DONGLE_NS_PIPE_TABLE_HDR];

	for (uint8_t pipe = REMAPPR_RADIO_PIPE_FIRST;
	     pipe <= REMAPPR_RADIO_PIPE_LAST; pipe++) {
		const struct remappr_hub_pipe *pp = &hub->pipe[pipe];
		bool online =
			(hub->failsafe.roster & (uint8_t)(1U << pipe)) != 0U;
		bool has_id = false;

		for (size_t i = 0; i < REMAPPR_PAIR_DEVICE_ID_LEN; i++) {
			if (pp->device_id[i] != 0U) {
				has_id = true;
				break;
			}
		}

		p[0] = pipe;
		p[1] = (uint8_t)((pp->bonded ? REMAPPR_DONGLE_PIPE_F_BONDED : 0U) |
				 (pp->session_up ? REMAPPR_DONGLE_PIPE_F_SESSION : 0U) |
				 (online ? REMAPPR_DONGLE_PIPE_F_ONLINE : 0U) |
				 (has_id ? REMAPPR_DONGLE_PIPE_F_HAS_ID : 0U) |
				 (pp->ctrl_owner != REMAPPR_ORIGIN_NONE
					  ? REMAPPR_DONGLE_PIPE_F_CTRL_LEASED
					  : 0U));
		hub_wr16(&p[2], pp->short_id);
		p[4] = pp->device_type;
		p[5] = pp->node_role;
		p[6] = pp->ctrl_owner;
		p[7] = pp->hop_count;
		p += REMAPPR_DONGLE_NS_PIPE_REC;
	}
	return (int)need;
}

/* ---- §7.2 dongle self-identification (COMMON ns, target_node == 0) ----------
 * A host's discovery opens with GET_DEVICE_INFO and, on proto_max >= 2, reads
 * GET_PERSONALITY_MAP to learn role = DONGLE and land on the node roster. The
 * dongle has no config store, so these are FIXED records (device-info just takes
 * the app firmware version). Wire layout mirrors control.c h_device_info /
 * h_personality_map and the §7.4 GET_LIMITS reply — the hub stays independent of
 * the control core (config_store etc.), so the few wire constants are mirrored
 * here with their control.h source noted. */
#define HUB_SELF_PROTO_MIN   1U
#define HUB_SELF_PROTO_MAX   2U   /* also speaks the universal (0xE2/UCH) protocol */
#define HUB_SELF_NS_COMMON   0x00U
#define HUB_SELF_NS_DONGLE   0x07U
/* §7.2 verb_mask quick-look (bit N set => opcode N served): the COMMON discovery
 * verbs the dongle answers about itself, and the DONGLE roster verbs. */
#define HUB_SELF_COMMON_MASK ((1U << 0x01) | (1U << 0x04) | (1U << 0x06) | (1U << 0x0A))
/* ENTER_BOOTLOADER (0x0B), on a board with a route software can enter. */
#define HUB_SELF_COMMON_BOOTLOADER (1U << 0x0B)
/* list-nodes(0x01) | get-node-info(0x02) | open-pair-window(0x03) | forget(0x04)
 * | clear-all-bonds(0x05) | get-master(0x06) | set-nkro(0x07) |
 * get-link-stats(0x08) | get-pipe-table(0x09) | change-channels(0x0B) — every
 * verb the dongle image's relay serves (dongle_relay.c serve_dongle_ns); keep the two
 * in step. Plus enter-bootloader(0x0A) on a board that declares a bootloader
 * entry. */
#define HUB_SELF_DONGLE_MASK                                                    \
	((1U << 0x01) | (1U << 0x02) | (1U << 0x03) | (1U << 0x04) | (1U << 0x05) | \
	 (1U << 0x06) | (1U << 0x07) | (1U << 0x08) | (1U << 0x09) | (1U << 0x0B))
#define HUB_SELF_DONGLE_BOOTLOADER (1U << 0x0A)

int remappr_dongle_self_device_info(const struct remappr_dongle_self *self,
				    uint8_t *resp, size_t resp_cap)
{
	if (self == NULL || resp == NULL || resp_cap < 16U) {
		return REMAPPR_RP_ENOSPC;
	}
	hub_wr16(&resp[0], HUB_SELF_PROTO_MIN);
	hub_wr16(&resp[2], HUB_SELF_PROTO_MAX);
	hub_wr16(&resp[4], self->schema_version);
	resp[6] = self->fw_major;
	resp[7] = self->fw_minor;
	resp[8] = self->fw_patch;
	hub_wr16(&resp[9], 0U); /* hw_rev */
	resp[11] = self->has_active ? 1U : 0U;
	hub_wr16(&resp[12], (uint16_t)(self->config_version & 0xFFFFU));
	hub_wr16(&resp[14], (uint16_t)(self->config_version >> 16));
	return 16;
}

int remappr_dongle_self_personality(const struct remappr_dongle_self *self,
				    uint8_t *resp, size_t resp_cap)
{
	if (self == NULL || resp == NULL) {
		return REMAPPR_RP_ENOSPC;
	}

	const uint8_t uid_len = (self->uid_len > REMAPPR_NODE_UID_LEN)
					? REMAPPR_NODE_UID_LEN : self->uid_len;
	/* hdr + {COMMON,DONGLE} + hw_caps + function_bits + cluster_id + uid */
	const size_t need = 4U + 2U * 3U + 4U + 4U + 8U + 1U + uid_len;
	size_t o = 0;

	if (resp_cap < need) {
		return REMAPPR_RP_ENOSPC;
	}
	resp[o++] = REMAPPR_ROLE_DONGLE;
	resp[o++] = REMAPPR_PERSONALITY_DONGLE;
	resp[o++] = REMAPPR_HUB_UCH_VERSION; /* proto_major (== REMAPPR_UCH_VERSION) */
	resp[o++] = 2U;                      /* ns_count: COMMON + DONGLE */
	resp[o++] = HUB_SELF_NS_COMMON;
	hub_wr16(&resp[o], HUB_SELF_COMMON_MASK |
				   (self->can_enter_bootloader ? HUB_SELF_COMMON_BOOTLOADER
							       : 0U));
	o += 2;
	resp[o++] = HUB_SELF_NS_DONGLE;
	hub_wr16(&resp[o], HUB_SELF_DONGLE_MASK |
				   (self->can_enter_bootloader ? HUB_SELF_DONGLE_BOOTLOADER
							       : 0U));
	o += 2;
	hub_wr16(&resp[o], (uint16_t)(self->hw_caps & 0xFFFFU)); /* hw_caps low  */
	o += 2;
	hub_wr16(&resp[o], (uint16_t)(self->hw_caps >> 16));     /* hw_caps high */
	o += 2;
	hub_wr16(&resp[o], (uint16_t)(self->function_bits & 0xFFFFU));
	o += 2;
	hub_wr16(&resp[o], (uint16_t)(self->function_bits >> 16));
	o += 2;
	memset(&resp[o], 0, 8U); /* cluster_id 0 */
	o += 8;
	resp[o++] = uid_len;
	memcpy(&resp[o], self->uid, uid_len);
	o += uid_len;
	return (int)o;
}

int remappr_dongle_self_limits(const struct remappr_dongle_self *self,
			       uint8_t max_outstanding, uint8_t *resp,
			       size_t resp_cap)
{
	if (self == NULL || resp == NULL || resp_cap < 16U) {
		return REMAPPR_RP_ENOSPC;
	}
	hub_wr16(&resp[0], 48U); /* max_unsealed_chunk (REMAPPR_CONTROL_MAX_UNSEALED_CHUNK) */
	hub_wr16(&resp[2], 16U); /* max_sealed_chunk   (REMAPPR_CONTROL_MAX_SEALED_CHUNK)   */
	hub_wr16(&resp[4], 64U); /* transport_frame_cap (REMAPPR_CONTROL_FRAME_CAP)         */
	hub_wr16(&resp[6], 16U); /* blob_align          (REMAPPR_CONTROL_BLOB_ALIGN)        */
	hub_wr16(&resp[8], self->max_config_bytes); /* 0 = no config store              */
	/* max_outstanding_requests: the caller's inbound-queue depth (the glue
	 * passes REMAPPR_CONTROL_MAX_OUTSTANDING — the hub stays independent of the
	 * control core), never above what the relay pending table can track. */
	resp[10] = (max_outstanding < REMAPPR_HUB_PENDING_MAX)
			   ? max_outstanding
			   : (uint8_t)REMAPPR_HUB_PENDING_MAX;
	resp[11] = 1U;           /* supports_fragmentation                                  */
	hub_wr16(&resp[12], 0U); /* §7.4 feature bitmask lo: dongle honors no keyboard      */
	hub_wr16(&resp[14], 0U); /* §7.4 feature bitmask hi: behavior/timing features       */
	return 16;
}

int remappr_dongle_route_decide(const struct remappr_hub *hub,
				const uint8_t *req, size_t len,
				struct remappr_dongle_route_out *d)
{
	if (d == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	memset(d, 0, sizeof(*d));
	d->kind = REMAPPR_ROUTE_DROP;

	if (hub == NULL || req == NULL || len < 1U + REMAPPR_HUB_UCH_LEN ||
	    req[0] != REMAPPR_HUB_UNIVERSAL_TAG) {
		return REMAPPR_RP_OK; /* not a RUCP frame -> DROP */
	}

	d->ns = req[REMAPPR_HUB_F_NS];
	d->request_id = req[REMAPPR_HUB_F_REQUEST_ID];
	d->target_node = hub_rd16(&req[REMAPPR_HUB_F_TARGET]);

	if (d->target_node == 0U) {
		/* Addressed to the dongle itself — the caller serves the DONGLE
		 * namespace locally (and ERR_CMDs other namespaces). */
		d->kind = REMAPPR_ROUTE_LOCAL_NS;
		return REMAPPR_RP_OK;
	}

	int pipe = remappr_hub_short_id_to_pipe(hub, d->target_node);

	if (pipe < 0) {
		d->kind = REMAPPR_ROUTE_NO_NODE; /* host gets a synthetic ERR_STATE */
		return REMAPPR_RP_OK;
	}
	d->pipe = (uint8_t)pipe;
	d->kind = REMAPPR_ROUTE_RELAY;
	return REMAPPR_RP_OK;
}
