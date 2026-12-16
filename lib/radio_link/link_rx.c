/*
 * Remappr radio link — receive path (beacon / handshake / control) (split out of link.c for navigability; see
 * link_internal.h). Pure logic over radio_proto + radio_crypto; all state is
 * in the caller-owned struct remappr_link. Cross-TU helpers use the rl_ prefix.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_link.h>
#include <remappr/wire_constants.h>

#include "link_internal.h"

#include <string.h>

/* ---- RX ------------------------------------------------------------------------- */

/* §17 session liveness. The beacon's ACK bit for our pipe means the dongle's
 * session took a frame from us within the last REMAPPR_RADIO_ACK_HOLD_PERIODS
 * beacons. A beacon inside that span after a HW-ACKed uplink, with the bit
 * clear, beacon after beacon, means our frames reach its radio but no session:
 * it dropped ours (the §17 abuse limit) and nothing else would tell us.
 * Resume, as after a channel hunt. The span outlives the beacon right after
 * our uplink, which we often miss while the radio comes back from TX. */
static int session_watch(struct remappr_link *link,
			 const struct remappr_radio_beacon *b)
{
	uint32_t since = b->epoch_us - link->uplink_acked_epoch;
	bool evidence = link->uplink_acked && since > 0U &&
			since <= REMAPPR_RADIO_ACK_HOLD_PERIODS * rl_period_of(link);

	if (link->state != REMAPPR_LINK_LINKED ||
	    (b->ack_bitmap & (1U << link->bond.link.pipe)) != 0U) {
		link->session_miss = 0U;
		return 0;
	}
	if (!evidence) {
		return 0;
	}
	if (++link->session_miss < REMAPPR_LINK_SESSION_MISS_MAX) {
		return 0;
	}
	link->session_miss = 0U;
	link->uplink_acked = false;

	int acts = rl_set_state(link, REMAPPR_LINK_SESSION);
	int err = rl_issue_handshake(link);

	return (err < 0) ? err : acts;
}

/* Back to LINKED (a session resume, or a short hunt on the kept session). */
static void rl_link_resumed(struct remappr_link *link)
{
	/* Push the current full keyboard state once linked — the dongle's
	 * failsafe released it while we were silent (§15). */
	link->kbd_acked = false;
	remappr_kbd_tx_change(&link->kbd_tx);
	/* Re-send the §5 role on every resume too (radio_proto.h REPORT_ROLE
	 * contract): a ROLE uplink is cleared when emitted, ACKed or not, so
	 * this is what repairs a lost one without waiting for a role change. */
	if (link->cfg.node_role != 0U) {
		link->role_pending = link->cfg.node_role;
	}
}

static int rx_beacon(struct remappr_link *link, const uint8_t *data,
		     size_t len, uint32_t now_us, struct remappr_link_out *out)
{
	struct remappr_radio_beacon b;
	int err = remappr_radio_beacon_decode(data, len, &b);

	if (err != REMAPPR_RP_OK) {
		return err;
	}

	/* Anchor + hop-map adoption (§16: devices never negotiate). */
	rl_drift_learn(link, b.epoch_us - now_us, now_us);
	link->epoch_offset = b.epoch_us - now_us;
	link->last_beacon_us = now_us;
	link->beacon_epoch = b.epoch_us;
	link->synced = true;
	link->scan_active = false;
	memcpy(link->map, b.channels, sizeof(link->map));
	link->map_count = b.ch_count;
	link->map_gen = b.map_gen;
	/* Delivery is the ESB HW ACK (remappr_link_tx_acked()); the beacon's
	 * ack_bitmap only says whether a session took it (session_watch). */

	int acts = session_watch(link, &b);

	if (acts < 0) {
		return acts;
	}
	acts |= rl_chanmem_adopt(link);

	/* Coming out of a short hunt: the dongle still holds our session (it keeps
	 * one across silence), so go on with it — counters continue, the replies
	 * staged under it still open. Else a bonded device owes a session resume
	 * before any input may flow (§17). Should the dongle have dropped it after
	 * all, session_watch sees our frames go untaken and re-establishes. */
	if (link->state == REMAPPR_LINK_SEARCHING && link->fast_resume &&
	    link->session.established && !remappr_session_needs_rekey(&link->session) &&
	    /* Signed: a beacon received just before the trip carries an earlier
	     * RX stamp than sync_lost_us. */
	    (int32_t)(now_us - link->sync_lost_us) < (int32_t)REMAPPR_LINK_FAST_RESUME_US) {
		link->fast_resume = false;
		link->session_miss = 0U;
		rl_link_resumed(link);
		acts |= rl_set_state(link, REMAPPR_LINK_LINKED);
	} else if (link->state == REMAPPR_LINK_SEARCHING) {
		acts |= rl_set_state(link, REMAPPR_LINK_SESSION);
		err = rl_issue_handshake(link);
		if (err < 0) {
			return err;
		}
	}

	/* Armed TOFU + open window -> kick off pairing (§17). */
	if (link->state == REMAPPR_LINK_UNPAIRED && link->want_pair &&
	    (b.flags & REMAPPR_RADIO_BEACON_PAIR_OPEN) != 0U &&
	    link->pair.state == REMAPPR_PAIR_DEV_IDLE) {
		err = rl_issue_handshake(link);
		if (err < 0) {
			return err;
		}
	}

	/* Follow the hop: listen where the NEXT beacon will be. */
	acts |= rl_emit_listen(link, out,
			    rl_channel_for_epoch(link,
					      b.epoch_us + rl_period_of(link)));
	return acts;
}

static int rx_handshake(struct remappr_link *link, const uint8_t *payload,
			size_t len, struct remappr_link_out *out)
{
	uint8_t scratch[REMAPPR_RADIO_PAIR_MAX];

	if (len < 1U) {
		return REMAPPR_RP_ETOOSHORT;
	}

	switch (payload[0]) {
	case REMAPPR_PAIR_OP_RSP: {
		int n = remappr_pair_dev_handle_rsp(&link->pair, payload, len,
						    scratch, sizeof(scratch));

		if (n < 0) {
			return n;
		}
		return rl_queue_handshake(link, REMAPPR_RADIO_PIPE_PAIRING,
				       scratch, n);
	}

	case REMAPPR_PAIR_OP_DONE: {
		int err = remappr_pair_dev_handle_done(&link->pair, payload,
						       len);

		if (err != REMAPPR_RC_OK) {
			return err;
		}

		/* Paired: hand the bond to the glue, move on to session
		 * establishment (fresh handshake, next contention slot). */
		link->bond.version = link->pair.version;
		link->bond.device_type = link->cfg.device_type;
		link->bond.link = link->pair.link;
		/* Learn our own RUCP §6 short relay address. The pairing wire is
		 * frozen and carries no short-id, but for a direct dongle bond the
		 * dongle assigns short_id == pipe (dongle_hub bond accept), so the
		 * assigned pipe IS our short-id. Persisted with the bond. */
		link->bond.short_id = link->pair.link.pipe;
		memcpy(link->bond.ltk, link->pair.ltk, REMAPPR_RADIO_LTK_LEN);
		link->bonded = true;
		link->want_pair = false;
		remappr_pair_dev_reset(&link->pair);
		out->bond = link->bond;

		int acts = REMAPPR_LINK_ACT_BOND_STORE |
			   rl_set_state(link, REMAPPR_LINK_SESSION);

		rl_clear_handshake(link);
		err = rl_issue_handshake(link);
		if (err < 0) {
			return err;
		}
		return acts;
	}

	case REMAPPR_PAIR_OP_SESSION_RSP: {
		int err = remappr_session_dev_complete(&link->session,
						       link->bond.ltk, payload,
						       len);

		if (err != REMAPPR_RC_OK) {
			return err;
		}
		rl_clear_handshake(link);
		link->resume_fail = 0U; /* resume succeeded — reset §17 re-arm counter */
		rl_link_resumed(link);
		return rl_set_state(link, REMAPPR_LINK_LINKED);
	}

	default:
		return REMAPPR_RP_EBADTYPE;
	}
}

/* Count a CTRL frame the session refused to open (relay_stats.h). */
static void count_ctrl_open_fail(struct remappr_link *link, int err)
{
	switch (err) {
	case REMAPPR_RC_EREPLAY:
		link->stat_relay[REMAPPR_RELAY_RX_REPLAY]++;
		return;
	case REMAPPR_RC_EAUTH:
		link->stat_mic_fail++; /* §20 lifetime counter */
		link->stat_relay[REMAPPR_RELAY_RX_AUTH]++;
		return;
	default:
		link->stat_relay[REMAPPR_RELAY_RX_BAD]++;
		return;
	}
}

/* Open a sealed downlink CTRL frame (RUCP §6 relay leg): the dongle forwarded an
 * app->node control frame as a CTRL report on our bonded pipe. Decrypt under the
 * session (CTRL class, peer = DONGLE) and hand the plaintext 0xE2 frame to the
 * glue. A §17 abuse trip drops the session and re-arms a resume. Every outcome
 * is counted in stat_relay. */
static int rx_ctrl(struct remappr_link *link, const uint8_t *data, size_t len,
		   const struct remappr_radio_view *v, uint32_t now_us,
		   struct remappr_link_out *out)
{
	if (link->state != REMAPPR_LINK_LINKED || !link->session.established) {
		link->stat_relay[REMAPPR_RELAY_RX_NOT_LINKED]++;
		return REMAPPR_RP_EINVAL; /* CTRL before a session is up */
	}
	if (len > REMAPPR_RADIO_PKT_MAX) {
		link->stat_relay[REMAPPR_RELAY_RX_BAD]++;
		return REMAPPR_RP_ETOOLONG;
	}

	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	bool drop = false;

	memcpy(buf, data, len);
	int err = remappr_session_open(&link->session, REMAPPR_SESSION_CTRL, buf,
				       len, v, now_us / 1000U, &drop);

	if (err != REMAPPR_RC_OK) {
		count_ctrl_open_fail(link, err);
	}
	if (err == REMAPPR_RC_EREPLAY) {
		return REMAPPR_RP_OK; /* benign duplicate (ESB retransmit) */
	}
	if (err != REMAPPR_RC_OK) {
		if (drop) {
			/* §17 abuse limit: tear the session down and resume, just
			 * like the rekey path — the dongle re-establishes on its
			 * next downlink. */
			link->stat_relay[REMAPPR_RELAY_RX_ABUSE]++;
			remappr_session_reset(&link->session);
			int acts = rl_set_state(link, REMAPPR_LINK_SESSION);
			int e2 = rl_issue_handshake(link);

			if (e2 < 0) {
				return e2;
			}
			return acts;
		}
		return err;
	}
	if (v->payload_len > sizeof(out->ctrl)) {
		link->stat_relay[REMAPPR_RELAY_RX_BAD]++;
		return REMAPPR_RP_ETOOLONG; /* cannot happen: CTRL cap == ctrl[] */
	}
	/* A decrypted downlink is as strong a liveness proof as a beacon: the dongle
	 * sealed it under the live session and we heard it on-channel this instant.
	 * Refresh supervision (as remappr_link_tx_acked does for an ACKed uplink) so a
	 * control burst — during which the node is deaf to beacons in its own TX windows
	 * and replies may go unACKed on a lossy link — cannot trip beacon-loss and flap
	 * the link out of LINKED mid-exchange (a flap tears the session, so the reply
	 * can no longer stage and the host sees a §6 relay timeout). */
	link->last_beacon_us = now_us;
	/* Open the control-grace window: the node is about to run the verb and stage
	 * a reply, all while beacon-deaf in its own TX slots. Holding the flap off for
	 * cfg.ctrl_grace_us keeps the whole request->stage->TX->ACK round-trip inside
	 * ONE LINKED window — the reply cannot fail to stage on a mid-exchange flap
	 * (remappr_link_service supervision). Bounded: a dead dongle stops sending
	 * downlinks, the grace lapses, and beacon-loss trips normally. */
	link->last_ctrl_us = now_us;

	/* A fresh authenticated inbound request supersedes any reply still staged in
	 * ctrl_pend. The §6 relay is synchronous request/response — the host sends the
	 * next request only after it has received the prior reply or let its round-trip
	 * time out — so a new request proves the prior reply's exchange is over. Retire
	 * it: otherwise a prior reply whose HW-ACK was lost to a flaky link keeps
	 * retrying (remappr_link_service) and head-of-line-blocks THIS request's reply
	 * out of the single ctrl_pend slot — remappr_link_send_ctrl then refuses to
	 * stage it (a reply already in flight) and the host sees a relay timeout. The
	 * staged bytes are the ONLY casualty; the host already has them or gave up. */
	/* Only a relay request (0xE2) ends the prior exchange: the ESB peer's
	 * node-bus pipe (0xE3) is full-duplex, its staged chunks must survive. */
	if (v->payload_len > 0U && buf[v->payload_off] == REMAPPR_WIRE_UNIVERSAL_TAG) {
		if (link->ctrl_pend_len > 0U) {
			link->stat_relay[REMAPPR_RELAY_TX_SUPERSEDED]++;
		}
		rl_ctrl_clear(link);
		rl_poll_open(link, now_us);
	}
	memcpy(out->ctrl, &buf[v->payload_off], v->payload_len);
	out->ctrl_len = (uint8_t)v->payload_len;
	link->stat_relay[REMAPPR_RELAY_RX_OK]++;
	return REMAPPR_LINK_ACT_CTRL_RX;
}

/* A sealed bond-REVOKE downlink (§17 re-pair fast-path): the dongle forgot us
 * (host CLEAR/FORGET) and tells us to drop the bond + re-arm at once. Opened
 * under the session (CTRL class) so a spoofed REVOKE fails the MIC and is
 * ignored — only the real dongle can force a re-pair. */
static int rx_revoke(struct remappr_link *link, const uint8_t *data, size_t len,
		     const struct remappr_radio_view *v, uint32_t now_us)
{
	if (link->state != REMAPPR_LINK_LINKED || !link->session.established) {
		return REMAPPR_RP_EINVAL; /* REVOKE before a session is up */
	}
	if (len > REMAPPR_RADIO_PKT_MAX) {
		return REMAPPR_RP_ETOOLONG;
	}

	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	bool drop = false;

	memcpy(buf, data, len);
	int err = remappr_session_open(&link->session, REMAPPR_SESSION_CTRL, buf,
				       len, v, now_us / 1000U, &drop);

	if (err != REMAPPR_RC_OK) {
		if (err == REMAPPR_RC_EAUTH) {
			link->stat_mic_fail++; /* §20 lifetime counter */
		}
		/* Forged or replayed REVOKE: ignore, never unpair on an unverified one. */
		return (err == REMAPPR_RC_EREPLAY) ? REMAPPR_RP_OK : err;
	}

	/* Authenticated: forget the bond and re-arm. The glue drops the persisted
	 * bond on ACT_BOND_CLEAR; unpair() scrubs the session we just opened. */
	remappr_link_unpair(link);
	return REMAPPR_LINK_ACT_BOND_CLEAR;
}

int remappr_link_rx(struct remappr_link *link, const uint8_t *data, size_t len,
		    uint32_t now_us, struct remappr_link_out *out)
{
	if (link == NULL || data == NULL || out == NULL || len == 0U) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (link->asleep) {
		return 0; /* a frame that raced the PHY going off */
	}

	if (data[0] == REMAPPR_RADIO_BEACON_TYPE) {
		return rx_beacon(link, data, len, now_us, out);
	}

	struct remappr_radio_view v;
	int err = remappr_radio_parse(data, len, &v);

	if (err != REMAPPR_RP_OK) {
		return err;
	}
	/* The dongle sends beacons + handshake frames, plus (RUCP §6) sealed CTRL
	 * frames relaying an app->node control request. */
	if (v.report == REMAPPR_RADIO_REPORT_CTRL) {
		return rx_ctrl(link, data, len, &v, now_us, out);
	}
	if (v.report == REMAPPR_RADIO_REPORT_REVOKE) {
		return rx_revoke(link, data, len, &v, now_us);
	}
	if (v.report != REMAPPR_RADIO_REPORT_PAIR) {
		return REMAPPR_RP_EBADTYPE;
	}
	return rx_handshake(link, &data[v.payload_off], v.payload_len, out);
}

