// Pattern check: no GoF pattern (-) — rejected — handshake and downlink handlers are guard-clause functions over one struct
/*
 * lib/peer_link follower core: lifecycle, the pairing and session handshakes,
 * the containers the hub's ACKs carry, and the PHY verdict on each frame
 * (docs/plans/universal-device-model.md §8.4). Frame choice and the sweep live in
 * follower_tx.c.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/peer_link.h>

#include <string.h>

#include "follower_internal.h"

static const uint8_t seed_default[] = REMAPPR_RADIO_CHANNEL_SEED_DEFAULT;

uint8_t remappr_plink_chan_start(const uint8_t addr_base[REMAPPR_PAIR_ADDR_LEN],
				 uint8_t count)
{
	uint32_t sum = 0U;

	if (addr_base == NULL || count == 0U) {
		return 0U;
	}
	for (size_t i = 0; i < REMAPPR_PAIR_ADDR_LEN; i++) {
		sum += addr_base[i];
	}
	return (uint8_t)(sum % count);
}

int pl_set_state(struct remappr_plink *link, enum remappr_plink_state st)
{
	if (link->state == st) {
		return 0;
	}
	link->state = st;
	return REMAPPR_PLINK_ACT_STATE;
}

static int chans_init(struct remappr_plink *link)
{
	const uint8_t *seed = link->cfg.chan_seed;
	size_t n = link->cfg.chan_seed_count;

	if (seed == NULL || n == 0U) {
		seed = seed_default;
		n = sizeof(seed_default);
	}
	n = (n > REMAPPR_LINK_SEED_MAX) ? REMAPPR_LINK_SEED_MAX : n;
	for (size_t i = 0; i < n; i++) {
		if (seed[i] > REMAPPR_RADIO_CHANNEL_MAX) {
			return REMAPPR_RP_EINVAL;
		}
		link->chans[i] = seed[i];
	}
	link->chan_count = (uint8_t)n;
	return REMAPPR_RP_OK;
}

static void home_channel(struct remappr_plink *link)
{
	link->chan = link->bonded
			     ? remappr_plink_chan_start(link->bond.link.addr_base, link->chan_count)
			     : 0U;
}

int remappr_plink_init(struct remappr_plink *link, const struct remappr_plink_config *cfg,
		       const struct remappr_link_bond *bond)
{
	if (link == NULL || cfg == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(link, 0, sizeof(*link));
	link->cfg = *cfg;
	if (link->cfg.keepalive_us == 0U) {
		link->cfg.keepalive_us = REMAPPR_PLINK_KEEPALIVE_US_DEFAULT;
	}
	if (link->cfg.loss_us == 0U) {
		link->cfg.loss_us = REMAPPR_PLINK_LOSS_US_DEFAULT;
	}
	if (link->cfg.air_us == 0U) {
		link->cfg.air_us = REMAPPR_PLINK_AIR_US_DEFAULT;
	}
	if (chans_init(link) != REMAPPR_RP_OK) {
		return REMAPPR_RP_EINVAL;
	}
	if (bond != NULL) {
		link->bond = *bond;
		link->bonded = true;
		link->state = REMAPPR_PLINK_SEARCHING; /* the first service starts the sweep */
	}
	home_channel(link);
	return REMAPPR_RP_OK;
}

void remappr_plink_reset(struct remappr_plink *link)
{
	if (link == NULL) {
		return;
	}
	remappr_pair_dev_reset(&link->pair);
	remappr_session_reset(&link->session);
	memset(link, 0, sizeof(*link));
}

enum remappr_plink_state remappr_plink_state_get(const struct remappr_plink *link)
{
	return link->state;
}

int remappr_plink_pair_start(struct remappr_plink *link, bool arm)
{
	if (link == NULL || link->bonded) {
		return REMAPPR_RP_EINVAL;
	}
	link->want_pair = arm;
	if (!arm) {
		remappr_pair_dev_reset(&link->pair);
		pl_pend_clear(link);
		link->hs_reply_owed = false;
	}
	return REMAPPR_RP_OK;
}

void remappr_plink_unpair(struct remappr_plink *link)
{
	if (link == NULL) {
		return;
	}
	remappr_session_reset(&link->session);
	remappr_pair_dev_reset(&link->pair);
	memset(&link->bond, 0, sizeof(link->bond));
	link->bonded = false;
	link->want_pair = true;
	link->state = REMAPPR_PLINK_UNPAIRED;
	link->sweeping = false;
	link->hs_reply_owed = false;
	link->more = false;
	link->echo_wait = false;
	link->deliver_owed = false;
	link->ctrl.count = 0U;
	pl_pend_clear(link);
	home_channel(link);
}

int pl_issue_handshake(struct remappr_plink *link, uint32_t now)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	uint8_t pipe;
	int n;

	if (!link->bonded && link->want_pair) {
		remappr_pair_dev_reset(&link->pair);
		n = remappr_pair_dev_start(&link->pair, link->cfg.device_type, link->cfg.proto_min,
					   link->cfg.proto_max, link->cfg.device_id,
					   link->cfg.node_role, payload, sizeof(payload));
		pipe = REMAPPR_RADIO_PIPE_PAIRING;
	} else if (link->bonded && !link->session.established) {
		n = remappr_session_dev_start(&link->session, payload, sizeof(payload));
		pipe = link->bond.link.pipe;
	} else {
		return 0;
	}
	if (n < 0) {
		return n;
	}
	link->hs_since = now;
	link->hs_reply_owed = false;
	return pl_pend_pair(link, pipe, REMAPPR_PLINK_K_HANDSHAKE, payload, (size_t)n);
}

/* ---- downlink ---------------------------------------------------------------- */

static int rx_pair_done(struct remappr_plink *link, const uint8_t *payload, size_t len,
			uint32_t now, struct remappr_plink_out *out)
{
	int err = remappr_pair_dev_handle_done(&link->pair, payload, len);

	if (err != REMAPPR_RC_OK) {
		return err;
	}
	link->bond.version = link->pair.version;
	link->bond.device_type = link->cfg.device_type;
	link->bond.link = link->pair.link;
	link->bond.short_id = link->pair.link.pipe; /* as lib/radio_link: short-id = pipe */
	memcpy(link->bond.ltk, link->pair.ltk, REMAPPR_RADIO_LTK_LEN);
	link->bonded = true;
	link->want_pair = false;
	link->hs_reply_owed = false;
	remappr_pair_dev_reset(&link->pair);
	out->bond = link->bond;
	home_channel(link);
	/* The hub moves to the bond's channel too: find it there and resume. */
	return REMAPPR_PLINK_ACT_BOND_STORE | pl_search(link, now);
}

static int rx_handshake(struct remappr_plink *link, const uint8_t *payload, size_t len,
			uint32_t now, struct remappr_plink_out *out)
{
	uint8_t scratch[REMAPPR_RADIO_PAIR_MAX];
	int n;

	if (len < 1U) {
		return REMAPPR_RP_ETOOSHORT;
	}
	switch (payload[0]) {
	case REMAPPR_PAIR_OP_RSP:
		if (link->bonded || link->pair.state != REMAPPR_PAIR_DEV_WAIT_RSP) {
			return 0; /* a repeat of one already handled */
		}
		n = remappr_pair_dev_handle_rsp(&link->pair, payload, len, scratch,
						sizeof(scratch));
		if (n < 0) {
			return n;
		}
		link->hs_since = now;
		link->hs_reply_owed = false;
		return pl_pend_pair(link, REMAPPR_RADIO_PIPE_PAIRING, REMAPPR_PLINK_K_HANDSHAKE,
				    scratch, (size_t)n);

	case REMAPPR_PAIR_OP_DONE:
		if (link->bonded || link->pair.state != REMAPPR_PAIR_DEV_WAIT_DONE) {
			return 0;
		}
		return rx_pair_done(link, payload, len, now, out);

	case REMAPPR_PAIR_OP_SESSION_RSP:
		if (link->state != REMAPPR_PLINK_SESSION || link->session.established) {
			return 0;
		}
		n = remappr_session_dev_complete(&link->session, link->bond.ltk, payload, len);
		if (n != REMAPPR_RC_OK) {
			return n;
		}
		link->hs_reply_owed = false;
		return pl_linked(link, now);

	default:
		return REMAPPR_RP_EBADTYPE;
	}
}

/* Open a sealed downlink (CTRL or REVOKE) under the session, in @p buf. A §17
 * abuse trip ends the session: resume. */
static int open_sealed(struct remappr_plink *link, uint8_t *buf, size_t len,
		       const struct remappr_radio_view *v, uint32_t now, int *acts)
{
	bool drop = false;
	int err;

	if (link->state != REMAPPR_PLINK_LINKED || !link->session.established) {
		return REMAPPR_RP_EINVAL;
	}
	err = remappr_session_open(&link->session, REMAPPR_SESSION_CTRL, buf, len, v,
				   now / 1000U, &drop);
	if (err == REMAPPR_RC_EAUTH) {
		link->stat_mic_fail++;
	}
	if (err != REMAPPR_RC_OK && drop) {
		remappr_session_reset(&link->session);
		*acts |= pl_set_state(link, REMAPPR_PLINK_SESSION);
		pl_pend_clear(link);
		int e2 = pl_issue_handshake(link, now);

		return (e2 < 0) ? e2 : err;
	}
	return err;
}

static int rx_frame(struct remappr_plink *link, const uint8_t *data, size_t len, uint32_t now,
		    struct remappr_plink_out *out)
{
	struct remappr_radio_view v;
	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	int acts = 0;
	int err = remappr_radio_parse(data, len, &v);

	if (err != REMAPPR_RP_OK) {
		return err;
	}
	if (v.report == REMAPPR_RADIO_REPORT_PAIR) {
		return rx_handshake(link, &data[v.payload_off], v.payload_len, now, out);
	}
	if (v.report != REMAPPR_RADIO_REPORT_CTRL && v.report != REMAPPR_RADIO_REPORT_REVOKE) {
		return REMAPPR_RP_EBADTYPE;
	}
	memcpy(buf, data, len);
	err = open_sealed(link, buf, len, &v, now, &acts);
	if (err == REMAPPR_RC_EREPLAY) {
		return acts; /* a container the hub sent again */
	}
	if (err != REMAPPR_RC_OK) {
		return (acts != 0) ? acts : err;
	}
	if (v.report == REMAPPR_RADIO_REPORT_REVOKE) {
		remappr_plink_unpair(link);
		return REMAPPR_PLINK_ACT_BOND_CLEAR | REMAPPR_PLINK_ACT_STATE;
	}
	memcpy(out->ctrl, &buf[v.payload_off], v.payload_len);
	out->ctrl_len = (uint8_t)v.payload_len;
	return REMAPPR_PLINK_ACT_CTRL_RX;
}

/* The echo of one of our POLLs: a time sample if that POLL was heard on its
 * first attempt (a retried one's send time is off by an unknown amount). */
static int rx_echo(struct remappr_plink *link, const uint8_t *p, struct remappr_plink_out *out)
{
	uint32_t t1 = pl_le32(p);

	for (size_t i = 0; i < REMAPPR_PLINK_POLL_RECS; i++) {
		if (link->polls[i].first_try && link->polls[i].t1 == t1) {
			link->polls[i].first_try = false; /* one sample per POLL */
			out->time_hub_us = pl_le32(&p[4]);
			out->time_local_us = t1 + link->cfg.air_us;
			return REMAPPR_PLINK_ACT_TIME;
		}
	}
	return 0;
}

/* The hub has no session for us: resume (the session we hold is useless). */
static int rx_resume(struct remappr_plink *link, uint32_t now)
{
	if (!link->bonded || link->state == REMAPPR_PLINK_SESSION ||
	    !link->session.established) {
		return 0;
	}
	remappr_session_reset(&link->session);
	pl_pend_clear(link);
	int acts = pl_set_state(link, REMAPPR_PLINK_SESSION);
	int err = pl_issue_handshake(link, now);

	return (err < 0) ? err : acts;
}

int pl_rx_container(struct remappr_plink *link, const struct remappr_plink_txres *res,
		    struct remappr_plink_out *out)
{
	const uint8_t *c = res->ack;
	int acts = 0;
	int r = 0;

	if (c == NULL || res->ack_len == 0U) {
		if ((link->more || link->echo_wait) &&
		    ++link->more_empty >= REMAPPR_PLINK_MORE_EMPTY_MAX) {
			link->more = false; /* what was owed never came: back to the keepalive */
			link->echo_wait = false;
		}
		return 0;
	}
	link->more = (c[0] & REMAPPR_PLINK_F_MORE) != 0U;
	link->more_empty = 0U;
	link->deliver_owed = true;
	if ((c[0] & REMAPPR_PLINK_F_ECHO) != 0U) {
		if (res->ack_len < 1U + REMAPPR_PLINK_ECHO_LEN) {
			return REMAPPR_RP_ETOOSHORT;
		}
		link->echo_wait = false;
		acts = rx_echo(link, &c[1], out);
	} else if (res->ack_len > 1U) {
		r = rx_frame(link, &c[1], res->ack_len - 1U, res->now_us, out);
		acts = (r > 0) ? r : 0;
	}
	/* RESUME after the frame: a frame sealed under the old session (a REVOKE)
	 * must still open. */
	if ((c[0] & REMAPPR_PLINK_F_RESUME) != 0U) {
		int rs = rx_resume(link, res->now_us);

		if (rs < 0) {
			return rs;
		}
		acts |= rs;
	}
	/* A frame that does not open is the hub's problem, not a reason to lose
	 * what the flags did. */
	return (r < 0 && acts == 0) ? r : acts;
}

/* ---- PHY verdict ---------------------------------------------------------------- */

/* The frame in flight was ACKed: retire it. */
static void retire(struct remappr_plink *link, int attempts, uint32_t now)
{
	switch (link->pend_kind) {
	case REMAPPR_PLINK_K_POLL:
		link->echo_wait = true;
		link->more_empty = 0U;
		link->polls[link->poll_next].t1 = link->pend_poll_t1;
		link->polls[link->poll_next].first_try = !link->pend_failed && attempts == 1;
		link->poll_next = (uint8_t)((link->poll_next + 1U) % REMAPPR_PLINK_POLL_RECS);
		break;
	case REMAPPR_PLINK_K_HANDSHAKE:
	case REMAPPR_PLINK_K_HS_POLL:
		link->hs_reply_owed = true;
		link->hs_poll_at = now + REMAPPR_PLINK_HS_POLL_US;
		break;
	default:
		break; /* input and CTRL left their queues when sealed */
	}
	pl_pend_clear(link);
}

/* An ACK while sweeping: this is the hub's channel. */
static int found(struct remappr_plink *link, uint32_t now)
{
	link->sweeping = false;
	if (link->session.established) {
		return pl_linked(link, now);
	}
	return pl_set_state(link, REMAPPR_PLINK_SESSION); /* the probe was our SESSION_REQ */
}

int remappr_plink_tx_done(struct remappr_plink *link, const struct remappr_plink_txres *res,
			  struct remappr_plink_out *out)
{
	int acts = 0;
	int r;

	if (link == NULL || res == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (link->pend_len == 0U) {
		return 0;
	}
	if (res->rc < 0) {
		link->pend_failed = true; /* kept: the same bytes go again */
		link->stat_tx_fail++;
		link->hs_poll_at = res->now_us + REMAPPR_PLINK_HS_POLL_US;
		if (link->state == REMAPPR_PLINK_SEARCHING) {
			pl_sweep_step(link, res->now_us);
		}
		return 0;
	}
	link->last_ack_us = res->now_us;
	link->deliver_owed = false; /* this frame proved the last container arrived */
	retire(link, res->rc, res->now_us);
	if (link->state == REMAPPR_PLINK_SEARCHING) {
		acts |= found(link, res->now_us);
	}
	r = pl_rx_container(link, res, out);
	return (r < 0) ? ((acts != 0) ? acts : r) : (acts | r);
}
