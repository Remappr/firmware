// Pattern check: no GoF pattern (-) — rejected — queue helpers and a fixed-priority frame choice in plain functions
/*
 * lib/peer_link follower core, transmit side: the input and CTRL queues, which
 * frame goes next (input, a due POLL, CTRL, a POLL for "more"), sealing, the
 * timers and the channel sweep (docs/plans/universal-device-model.md §8.4).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/peer_link.h>

#include <string.h>

#include "follower_internal.h"

/* The full-state input reports, in remappr_plink.st order. */
static const struct {
	uint8_t report;
	uint8_t len;
} st_kinds[4] = {
	{ REMAPPR_RADIO_REPORT_KBD_STATE, REMAPPR_RADIO_KBD_PAYLOAD },
	{ REMAPPR_RADIO_REPORT_KBD_EXT, REMAPPR_RADIO_KBD_EXT_PAYLOAD },
	{ REMAPPR_RADIO_REPORT_CONSUMER, REMAPPR_RADIO_CONSUMER_PAYLOAD },
	{ REMAPPR_RADIO_REPORT_SYSTEM, REMAPPR_RADIO_SYSTEM_PAYLOAD },
};
#define ST_KINDS 4U
#define NO_INPUT 0xFFU
#define MOUSE_IDX ST_KINDS /* pick_input's index for the mouse queue */

void pl_pend_clear(struct remappr_plink *link)
{
	link->pend_len = 0U;
	link->pend_kind = REMAPPR_PLINK_K_NONE;
	link->pend_failed = false;
}

int pl_pend_pair(struct remappr_plink *link, uint8_t pipe, uint8_t kind,
		 const uint8_t *payload, size_t len)
{
	int n = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0U, payload, len, link->pend,
				    sizeof(link->pend), NULL);

	if (n < 0) {
		return n;
	}
	link->pend_len = (uint8_t)n;
	link->pend_pipe = pipe;
	link->pend_kind = kind;
	link->pend_failed = false;
	return 0;
}

/* Build and seal @p payload as @p report on the bonded pipe. */
static int pend_sealed(struct remappr_plink *link, uint8_t kind, uint8_t report,
		       const uint8_t *payload, size_t len)
{
	struct remappr_radio_view v;
	enum remappr_session_class cls = (report == REMAPPR_RADIO_REPORT_CTRL)
						 ? REMAPPR_SESSION_CTRL
						 : REMAPPR_SESSION_INPUT;
	int n = remappr_radio_build(report, 0U, payload, len, link->pend, sizeof(link->pend), &v);

	if (n < 0) {
		return n;
	}
	int err = remappr_session_seal(&link->session, cls, link->pend, (size_t)n, &v);

	if (err != REMAPPR_RC_OK) {
		return err;
	}
	link->pend_len = (uint8_t)n;
	link->pend_pipe = link->bond.link.pipe;
	link->pend_kind = kind;
	link->pend_failed = false;
	return 0;
}

/* ---- queues ---------------------------------------------------------------------- */

static void st_push(struct remappr_plink_stateq *q, const uint8_t *data, uint8_t len,
		    uint32_t now)
{
	uint8_t slot;

	if (q->count == REMAPPR_PLINK_STATE_DEPTH) {
		slot = (uint8_t)((q->head + q->count - 1U) % REMAPPR_PLINK_STATE_DEPTH);
	} else {
		slot = (uint8_t)((q->head + q->count) % REMAPPR_PLINK_STATE_DEPTH);
		q->count++;
	}
	memcpy(q->data[slot], data, len);
	q->at[slot] = now;
}

int remappr_plink_input_state(struct remappr_plink *link, uint8_t report,
			      const uint8_t *payload, uint32_t now_us)
{
	if (link == NULL || payload == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	for (size_t i = 0; i < ST_KINDS; i++) {
		if (st_kinds[i].report != report) {
			continue;
		}
		struct remappr_plink_stateq *q = &link->st[i];

		memcpy(q->cur, payload, st_kinds[i].len);
		q->seen = true;
		st_push(q, payload, st_kinds[i].len, now_us);
		return REMAPPR_RP_OK;
	}
	return REMAPPR_RP_EINVAL;
}

static int16_t sat16(int32_t v)
{
	return (int16_t)((v > INT16_MAX) ? INT16_MAX : ((v < INT16_MIN) ? INT16_MIN : v));
}

static int8_t sat8(int32_t v)
{
	return (int8_t)((v > INT8_MAX) ? INT8_MAX : ((v < INT8_MIN) ? INT8_MIN : v));
}

int remappr_plink_input_mouse(struct remappr_plink *link,
			      const struct remappr_radio_mouse *m, uint32_t now_us)
{
	if (link == NULL || m == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	uint8_t tail = (uint8_t)((link->mouse_head + link->mouse_count + REMAPPR_PLINK_MOUSE_DEPTH -
				  1U) % REMAPPR_PLINK_MOUSE_DEPTH);
	bool same = link->mouse_count > 0U && link->mouse[tail].buttons == m->buttons;

	if (link->mouse_count < REMAPPR_PLINK_MOUSE_DEPTH && !same) {
		tail = (uint8_t)((link->mouse_head + link->mouse_count) % REMAPPR_PLINK_MOUSE_DEPTH);
		link->mouse_count++;
		link->mouse[tail] = *m;
		link->mouse_at[tail] = now_us;
		return REMAPPR_RP_OK;
	}
	/* Same buttons (or a full queue): add the motion to the newest frame. */
	struct remappr_radio_mouse *t = &link->mouse[tail];

	t->buttons = m->buttons;
	t->dx = sat16((int32_t)t->dx + m->dx);
	t->dy = sat16((int32_t)t->dy + m->dy);
	t->wheel = sat8((int32_t)t->wheel + m->wheel);
	t->hwheel = sat8((int32_t)t->hwheel + m->hwheel);
	return REMAPPR_RP_OK;
}

int remappr_plink_send_ctrl(struct remappr_plink *link, const uint8_t *frame, size_t len)
{
	if (link == NULL || frame == NULL || len == 0U || len > REMAPPR_RADIO_CTRL_MAX) {
		return REMAPPR_RP_EINVAL;
	}
	struct remappr_plink_ctrlq *q = &link->ctrl;

	if (q->count == CONFIG_REMAPPR_PEER_LINK_CTRL_DEPTH) {
		return REMAPPR_RP_ENOSPC;
	}
	uint8_t slot = (uint8_t)((q->head + q->count) % CONFIG_REMAPPR_PEER_LINK_CTRL_DEPTH);

	memcpy(q->data[slot], frame, len);
	q->len[slot] = (uint8_t)len;
	q->count++;
	return REMAPPR_RP_OK;
}

/* ---- state changes ------------------------------------------------------------- */

int pl_search(struct remappr_plink *link, uint32_t now)
{
	link->sweeping = true;
	link->sweep_since = now;
	link->pass_since = now;
	link->sweep_wait_until = now;
	link->pass_left = link->chan_count;
	link->more = false;
	link->echo_wait = false;
	link->deliver_owed = false;
	link->stat_sweeps++;
	/* What was in flight is dropped, and mouse motion with it: a frame heard
	 * whose ACK was lost must not be counted twice. Full states go again on
	 * the relink. */
	pl_pend_clear(link);
	link->mouse_count = 0U;
	return pl_set_state(link, REMAPPR_PLINK_SEARCHING);
}

int pl_linked(struct remappr_plink *link, uint32_t now)
{
	for (size_t i = 0; i < ST_KINDS; i++) {
		if (link->st[i].seen || i == 0U) {
			st_push(&link->st[i], link->st[i].cur, st_kinds[i].len, now);
		}
	}
	link->last_poll_us = now - link->cfg.keepalive_us; /* a POLL at once, for the time */
	return pl_set_state(link, REMAPPR_PLINK_LINKED);
}

void pl_sweep_step(struct remappr_plink *link, uint32_t now)
{
	link->chan = (uint8_t)((link->chan + 1U) % link->chan_count);
	if (link->pass_left > 1U) {
		link->pass_left--;
		return;
	}
	/* A pass is done. Fast at first, then one pass a second. */
	link->pass_left = link->chan_count;
	if (pl_due(now, link->sweep_since + REMAPPR_PLINK_FAST_SWEEP_US)) {
		uint32_t next = link->pass_since + REMAPPR_PLINK_SLOW_PASS_US;

		link->pass_since = pl_due(now, next) ? now : next;
	} else {
		link->pass_since = now;
	}
	link->sweep_wait_until = link->pass_since;
}

/* ---- frame choice ---------------------------------------------------------------- */

#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
static uint16_t age_us(uint32_t now, uint32_t at)
{
	uint32_t age = now - at;

	return (uint16_t)((age > UINT16_MAX) ? UINT16_MAX : age);
}
#endif

/* The queue whose head reached the link first, or NO_INPUT. */
static uint8_t pick_input(const struct remappr_plink *link)
{
	uint8_t best = NO_INPUT;
	uint32_t best_at = 0U;

	for (uint8_t i = 0; i < ST_KINDS; i++) {
		const struct remappr_plink_stateq *q = &link->st[i];

		if (q->count > 0U && (best == NO_INPUT || (int32_t)(q->at[q->head] - best_at) < 0)) {
			best = i;
			best_at = q->at[q->head];
		}
	}
	if (link->mouse_count > 0U &&
	    (best == NO_INPUT || (int32_t)(link->mouse_at[link->mouse_head] - best_at) < 0)) {
		best = MOUSE_IDX;
	}
	return best;
}

static int send_input(struct remappr_plink *link, uint8_t idx, uint32_t now)
{
	uint8_t payload[REMAPPR_RADIO_KBD_PAYLOAD + REMAPPR_RADIO_PEER_AGE_LEN];
	uint8_t report;
	uint8_t len;
	uint32_t at;

	if (idx == MOUSE_IDX) {
		report = REMAPPR_RADIO_REPORT_MOUSE;
		len = REMAPPR_RADIO_MOUSE_PAYLOAD;
		at = link->mouse_at[link->mouse_head];
		(void)remappr_radio_mouse_encode(&link->mouse[link->mouse_head], payload);
		link->mouse_head = (uint8_t)((link->mouse_head + 1U) % REMAPPR_PLINK_MOUSE_DEPTH);
		link->mouse_count--;
	} else {
		struct remappr_plink_stateq *q = &link->st[idx];

		report = st_kinds[idx].report;
		len = st_kinds[idx].len;
		at = q->at[q->head];
		memcpy(payload, q->data[q->head], len);
		q->head = (uint8_t)((q->head + 1U) % REMAPPR_PLINK_STATE_DEPTH);
		q->count--;
	}
#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
	uint16_t age = age_us(now, at);

	payload[len++] = (uint8_t)age;
	payload[len++] = (uint8_t)(age >> 8);
#else
	(void)now;
	(void)at;
#endif
	return pend_sealed(link, REMAPPR_PLINK_K_INPUT, report, payload, len);
}

static int send_poll(struct remappr_plink *link, uint32_t now)
{
	uint8_t payload[REMAPPR_RADIO_POLL_PAYLOAD] = {
		(uint8_t)now, (uint8_t)(now >> 8), (uint8_t)(now >> 16), (uint8_t)(now >> 24),
	};
	int err = pend_sealed(link, REMAPPR_PLINK_K_POLL, REMAPPR_RADIO_REPORT_POLL, payload,
			      sizeof(payload));

	if (err == 0) {
		link->pend_poll_t1 = now;
		link->last_poll_us = now;
	}
	return err;
}

static int send_ctrl(struct remappr_plink *link)
{
	struct remappr_plink_ctrlq *q = &link->ctrl;
	int err = pend_sealed(link, REMAPPR_PLINK_K_CTRL, REMAPPR_RADIO_REPORT_CTRL,
			      q->data[q->head], q->len[q->head]);

	q->head = (uint8_t)((q->head + 1U) % CONFIG_REMAPPR_PEER_LINK_CTRL_DEPTH);
	q->count--;
	return err;
}

/* LINKED: input, then a due POLL, then CTRL, then a nudge for what the hub's
 * slot holds or will hold. */
static int pick_linked(struct remappr_plink *link, uint32_t now)
{
	uint8_t idx = pick_input(link);

	if (idx != NO_INPUT) {
		return send_input(link, idx, now);
	}
	if (pl_due(now, link->last_poll_us + link->cfg.keepalive_us)) {
		return send_poll(link, now);
	}
	if (link->ctrl.count > 0U) {
		return send_ctrl(link);
	}
	if (link->more || link->echo_wait || link->deliver_owed) {
		return pl_pend_pair(link, link->bond.link.pipe, REMAPPR_PLINK_K_NUDGE, NULL, 0U);
	}
	return 0;
}

/* A handshake in flight: poll for its reply on the handshake's pipe. */
static int pick_handshake(struct remappr_plink *link, uint32_t now)
{
	uint8_t pipe = link->bonded ? link->bond.link.pipe : REMAPPR_RADIO_PIPE_PAIRING;

	if (!link->hs_reply_owed) {
		return pl_issue_handshake(link, now);
	}
	if (!pl_due(now, link->hs_poll_at)) {
		return 0;
	}
	return pl_pend_pair(link, pipe, REMAPPR_PLINK_K_HS_POLL, NULL, 0U);
}

static int pick(struct remappr_plink *link, uint32_t now)
{
	switch (link->state) {
	case REMAPPR_PLINK_UNPAIRED:
		return link->want_pair ? pick_handshake(link, now) : 0;
	case REMAPPR_PLINK_SEARCHING:
		/* The probe: a POLL with a session, else our SESSION_REQ. */
		return link->session.established ? send_poll(link, now)
						 : pl_issue_handshake(link, now);
	case REMAPPR_PLINK_SESSION:
		return pick_handshake(link, now);
	case REMAPPR_PLINK_LINKED:
		return pick_linked(link, now);
	default:
		return 0;
	}
}

/* ---- timers ------------------------------------------------------------------- */

static int supervise(struct remappr_plink *link, uint32_t now)
{
	bool lost = pl_due(now, link->last_ack_us + link->cfg.loss_us);
	bool hs_late = link->hs_reply_owed &&
		       pl_due(now, link->hs_since + (link->bonded ? REMAPPR_PLINK_SESSION_RETRY_US
								  : REMAPPR_PLINK_PAIR_RETRY_US));

	switch (link->state) {
	case REMAPPR_PLINK_SEARCHING:
		return link->sweeping ? 0 : pl_search(link, now);
	case REMAPPR_PLINK_LINKED:
	case REMAPPR_PLINK_SESSION:
		if (lost) {
			return pl_search(link, now);
		}
		break;
	default:
		break;
	}
	if (hs_late && link->pend_len == 0U) {
		/* No reply: a fresh handshake (new keys or salt), not a replay. */
		link->hs_reply_owed = false;
		remappr_pair_dev_reset(&link->pair);
	}
	return 0;
}

static bool may_send(const struct remappr_plink *link, uint32_t now)
{
	if (link->state == REMAPPR_PLINK_SEARCHING) {
		return pl_due(now, link->sweep_wait_until);
	}
	/* A handshake frame nobody ACKed: not again at full speed. */
	return !(link->pend_failed && link->state != REMAPPR_PLINK_LINKED &&
		 !pl_due(now, link->hs_poll_at));
}

static uint8_t tx_channel(const struct remappr_plink *link)
{
	return link->chans[link->bonded ? link->chan : 0U];
}

int remappr_plink_service(struct remappr_plink *link, uint32_t now_us,
			  struct remappr_plink_out *out)
{
	if (link == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));
	int acts = supervise(link, now_us);

	if (link->pend_len == 0U) {
		int err = pick(link, now_us);

		if (err < 0) {
			return err;
		}
	}
	if (link->pend_len == 0U || !may_send(link, now_us)) {
		return acts;
	}
	memcpy(out->tx, link->pend, link->pend_len);
	out->tx_len = link->pend_len;
	out->tx_pipe = link->pend_pipe;
	out->tx_channel = tx_channel(link);
	return acts | REMAPPR_PLINK_ACT_TX;
}

static uint32_t until(uint32_t now, uint32_t at)
{
	return pl_due(now, at) ? 0U : at - now;
}

static uint32_t min32(uint32_t a, uint32_t b)
{
	return (a < b) ? a : b;
}

uint32_t remappr_plink_next_wakeup(const struct remappr_plink *link, uint32_t now_us)
{
	if (link == NULL) {
		return UINT32_MAX;
	}
	if (link->pend_len > 0U) {
		return may_send(link, now_us) ? 0U
					      : until(now_us, (link->state == REMAPPR_PLINK_SEARCHING)
								      ? link->sweep_wait_until
								      : link->hs_poll_at);
	}
	switch (link->state) {
	case REMAPPR_PLINK_UNPAIRED:
		if (!link->want_pair) {
			return UINT32_MAX;
		}
		return link->hs_reply_owed
			       ? min32(until(now_us, link->hs_poll_at),
				       until(now_us, link->hs_since + REMAPPR_PLINK_PAIR_RETRY_US))
			       : 0U;
	case REMAPPR_PLINK_SESSION:
		return link->hs_reply_owed
			       ? min32(until(now_us, link->hs_poll_at),
				       until(now_us, link->last_ack_us + link->cfg.loss_us))
			       : 0U;
	case REMAPPR_PLINK_LINKED:
		if (pick_input(link) != NO_INPUT || link->ctrl.count > 0U || link->more ||
		    link->echo_wait || link->deliver_owed) {
			return 0U;
		}
		return min32(until(now_us, link->last_poll_us + link->cfg.keepalive_us),
			     until(now_us, link->last_ack_us + link->cfg.loss_us));
	default:
		return 0U; /* SEARCHING: the next probe */
	}
}
