/*
 * Remappr main/coordinator election (see lib/node_proto/include/remappr/node_election.h, §6).
 * Pure logic, injected wall clock — no I/O, no allocation — so it runs
 * identically under the node_bus subsystem and the cluster simulator and is
 * unit-tested/fuzzed on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_election.h>
#include <remappr/byte_order.h>

/* ---- score comparison (§6) ----------------------------------------------- */

int remappr_election_score_cmp(const struct remappr_election_score *a,
			       const struct remappr_election_score *b)
{
	if (a == NULL || b == NULL) {
		return 0;
	}
	if (a->transport_class != b->transport_class) {
		return (a->transport_class > b->transport_class) ? 1 : -1;
	}
	if (a->config_priority != b->config_priority) {
		return (a->config_priority > b->config_priority) ? 1 : -1;
	}
	if (a->config_crc_valid != b->config_crc_valid) {
		return a->config_crc_valid ? 1 : -1;
	}
	/* Inverted UID: the LOWEST hardware UID is the strongest tiebreak. The
	 * uid[] tail past uid_len is zero by convention (decode guarantees it),
	 * so a fixed-width compare orders shorter-but-lower UIDs correctly. */
	for (uint8_t i = 0; i < REMAPPR_HELLO_UID_MAX; i++) {
		if (a->uid[i] != b->uid[i]) {
			return (a->uid[i] < b->uid[i]) ? 1 : -1;
		}
	}
	return 0;
}

/* ---- ELECTION_OFFER serde ------------------------------------------------ */

int remappr_election_offer_encode(const struct remappr_election_offer *o,
				  uint8_t *out, size_t out_cap)
{
	size_t len;

	if (o == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (o->score.uid_len > REMAPPR_HELLO_UID_MAX) {
		return REMAPPR_NP_EINVAL;
	}

	len = (size_t)REMAPPR_ELECTION_OFFER_WIRE_MIN + o->score.uid_len;
	if (out_cap < len) {
		return REMAPPR_NP_ENOSPC;
	}

	wr_u16(&out[0], o->epoch);
	out[2] = o->score.transport_class;
	out[3] = o->score.config_priority;
	out[4] = o->score.config_crc_valid ? 0x01 : 0x00;
	out[5] = o->score.uid_len;
	for (uint8_t i = 0; i < o->score.uid_len; i++) {
		out[REMAPPR_ELECTION_OFFER_WIRE_MIN + i] = o->score.uid[i];
	}
	return (int)len;
}

int remappr_election_offer_decode(const uint8_t *in, size_t len,
				  struct remappr_election_offer *o)
{
	uint8_t uid_len;

	if (in == NULL || o == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_ELECTION_OFFER_WIRE_MIN) {
		return REMAPPR_NP_ETOOSHORT;
	}

	uid_len = in[5];
	if (uid_len > REMAPPR_HELLO_UID_MAX) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < (size_t)REMAPPR_ELECTION_OFFER_WIRE_MIN + uid_len) {
		return REMAPPR_NP_ETOOSHORT;
	}

	o->epoch                  = rd_u16(&in[0]);
	o->score.transport_class  = in[2];
	o->score.config_priority  = in[3];
	o->score.config_crc_valid = (in[4] & 0x01) != 0;
	o->score.uid_len          = uid_len;
	for (uint8_t i = 0; i < uid_len; i++) {
		o->score.uid[i] = in[REMAPPR_ELECTION_OFFER_WIRE_MIN + i];
	}
	/* Zero the tail so score_cmp() is deterministic. */
	for (uint8_t i = uid_len; i < REMAPPR_HELLO_UID_MAX; i++) {
		o->score.uid[i] = 0;
	}
	return REMAPPR_NP_OK;
}

/* ---- BEACON serde -------------------------------------------------------- */

int remappr_beacon_encode(const struct remappr_beacon *b,
			  uint8_t *out, size_t out_cap)
{
	if (b == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (out_cap < REMAPPR_BEACON_WIRE) {
		return REMAPPR_NP_ENOSPC;
	}
	wr_u16(&out[0], b->epoch);
	wr_u16(&out[2], b->root);
	out[4] = b->depth;
	return REMAPPR_BEACON_WIRE;
}

int remappr_beacon_decode(const uint8_t *in, size_t len,
			  struct remappr_beacon *b)
{
	if (in == NULL || b == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_BEACON_WIRE) {
		return REMAPPR_NP_ETOOSHORT;
	}
	b->epoch = rd_u16(&in[0]);
	b->root  = rd_u16(&in[2]);
	b->depth = in[4];
	return REMAPPR_NP_OK;
}

/* ---- MAIN_HANDOVER serde ------------------------------------------------- */

int remappr_main_handover_encode(const struct remappr_main_handover *h,
				 uint8_t *out, size_t out_cap)
{
	size_t off;

	if (h == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (h->pending_count > REMAPPR_HANDOVER_MAX_PENDING ||
	    h->pressed_count > REMAPPR_HANDOVER_MAX_PRESSED) {
		return REMAPPR_NP_EINVAL;
	}

	off = (size_t)REMAPPR_HANDOVER_WIRE_MIN +
	      (size_t)h->pending_count * 3u + (size_t)h->pressed_count * 2u;
	if (out_cap < off) {
		return REMAPPR_NP_ENOSPC;
	}

	wr_u16(&out[0], h->epoch);
	wr_u32(&out[2], h->active_layers);
	out[6] = h->pending_count;
	off = 7;
	for (uint8_t i = 0; i < h->pending_count; i++) {
		wr_u16(&out[off], h->pending[i].key_id);
		out[off + 2] = h->pending[i].kind;
		off += 3;
	}
	out[off++] = h->pressed_count;
	for (uint8_t i = 0; i < h->pressed_count; i++) {
		wr_u16(&out[off], h->pressed[i]);
		off += 2;
	}
	return (int)off;
}

int remappr_main_handover_decode(const uint8_t *in, size_t len,
				 struct remappr_main_handover *h)
{
	uint8_t pending_count, pressed_count;
	size_t off;

	if (in == NULL || h == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < REMAPPR_HANDOVER_WIRE_MIN) {
		return REMAPPR_NP_ETOOSHORT;
	}

	pending_count = in[6];
	if (pending_count > REMAPPR_HANDOVER_MAX_PENDING) {
		return REMAPPR_NP_EINVAL;
	}
	/* pending block + the pressed_count byte must fit. */
	off = 7u + (size_t)pending_count * 3u;
	if (len < off + 1u) {
		return REMAPPR_NP_ETOOSHORT;
	}
	pressed_count = in[off];
	if (pressed_count > REMAPPR_HANDOVER_MAX_PRESSED) {
		return REMAPPR_NP_EINVAL;
	}
	if (len < off + 1u + (size_t)pressed_count * 2u) {
		return REMAPPR_NP_ETOOSHORT;
	}

	h->epoch         = rd_u16(&in[0]);
	h->active_layers = rd_u32(&in[2]);
	h->pending_count = pending_count;
	off = 7;
	for (uint8_t i = 0; i < pending_count; i++) {
		h->pending[i].key_id = rd_u16(&in[off]);
		h->pending[i].kind   = in[off + 2];
		off += 3;
	}
	h->pressed_count = pressed_count;
	off++; /* skip pressed_count byte */
	for (uint8_t i = 0; i < pressed_count; i++) {
		h->pressed[i] = rd_u16(&in[off]);
		off += 2;
	}
	return REMAPPR_NP_OK;
}

/* ==========================================================================
 * Election FSM
 * ========================================================================== */

void remappr_election_init(struct remappr_election *e,
			   const struct remappr_election_config *cfg)
{
	if (e == NULL) {
		return;
	}
	e->cfg = cfg;
	e->state = REMAPPR_ELECT_IDLE;
	e->epoch = 0;
	e->main_id = 0;
	e->deadline_ms = 0;
	e->last_hb_tx_ms = 0;
	e->last_hb_rx_ms = 0;
	for (uint8_t i = 0; i < REMAPPR_HELLO_UID_MAX; i++) {
		e->best.uid[i] = 0;
	}
	e->best.transport_class = 0;
	e->best.config_priority = 0;
	e->best.config_crc_valid = false;
	e->best.uid_len = 0;
	e->link_up = false;
	e->link_since_ms = 0;
	e->demote_pending = false;
	e->demote_at_ms = 0;
	e->demote_to = e->best;
	e->handed_over = false;
	e->last_handover_ms = 0;
	e->last_challenge_ms = 0;
}

void remappr_election_link_up(struct remappr_election *e, uint32_t now_ms)
{
	if (e == NULL || e->link_up) {
		return; /* already up — keep the original since-timestamp */
	}
	e->link_up = true;
	e->link_since_ms = now_ms;
}

void remappr_election_link_down(struct remappr_election *e, uint32_t now_ms)
{
	if (e == NULL) {
		return;
	}
	e->link_up = false;
	e->link_since_ms = now_ms;
}

bool remappr_election_can_campaign(const struct remappr_election *e,
				   uint32_t now_ms)
{
	if (e == NULL || e->cfg == NULL) {
		return false;
	}
	if (e->cfg->candidacy_stable_ms == 0) {
		return true; /* gate disabled */
	}
	if (!e->link_up) {
		return false;
	}
	return (uint32_t)(now_ms - e->link_since_ms) >= e->cfg->candidacy_stable_ms;
}

uint32_t remappr_election_start(struct remappr_election *e, uint32_t now_ms)
{
	if (e == NULL || e->cfg == NULL) {
		return REMAPPR_ELECT_ACT_NONE;
	}
	if (!remappr_election_can_campaign(e, now_ms)) {
		return REMAPPR_ELECT_ACT_NONE; /* §6 hysteresis gate */
	}
	e->demote_pending = false;
	e->epoch++;
	e->state = REMAPPR_ELECT_CANDIDATE;
	e->best = e->cfg->self;
	e->main_id = e->cfg->my_node_id;
	e->deadline_ms = now_ms + e->cfg->t_elect_ms;
	return REMAPPR_ELECT_ACT_BROADCAST_OFFER;
}

uint32_t remappr_election_rx_offer(struct remappr_election *e,
				   const struct remappr_election_offer *o,
				   uint32_t now_ms)
{
	if (e == NULL || e->cfg == NULL || o == NULL) {
		return REMAPPR_ELECT_ACT_NONE;
	}
	if (o->epoch < e->epoch) {
		return REMAPPR_ELECT_ACT_NONE; /* stale */
	}

	if (o->epoch > e->epoch) {
		/* A newer election is under way — join it in this epoch. */
		e->epoch = o->epoch;
		e->state = REMAPPR_ELECT_CANDIDATE;
		e->demote_pending = false;
		e->deadline_ms = now_ms + e->cfg->t_elect_ms;
		if (remappr_election_score_cmp(&e->cfg->self, &o->score) >= 0) {
			e->best = e->cfg->self;
			return REMAPPR_ELECT_ACT_BROADCAST_OFFER;
		}
		e->best = o->score;
		return REMAPPR_ELECT_ACT_NONE; /* we can't win — await the beacon */
	}

	/* Same epoch. */
	if (e->state == REMAPPR_ELECT_MAIN) {
		if (remappr_election_score_cmp(&o->score, &e->cfg->self) <= 0) {
			return REMAPPR_ELECT_ACT_NONE; /* we still out-score it */
		}
		/* A stronger candidate appeared. Without a configured demotion
		 * delay, yield immediately (un-hysteresed core behavior). */
		if (e->cfg->demotion_delay_ms == 0) {
			e->state = REMAPPR_ELECT_FOLLOWER;
			e->last_hb_rx_ms = now_ms;
			e->best = o->score;
			return REMAPPR_ELECT_ACT_BECOME_FOLLOWER |
			       REMAPPR_ELECT_ACT_HID_RELEASE_ALL;
		}
		/* Hysteresis (§6): hold the working main and arm a delayed,
		 * rate-limited voluntary handover. Re-arming for an even stronger
		 * candidate only updates the target, never the (earliest) deadline,
		 * so a burst of offers still yields exactly one handover. */
		if (!e->demote_pending) {
			uint32_t at = now_ms + e->cfg->demotion_delay_ms;

			if (e->handed_over) {
				uint32_t floor = e->last_handover_ms +
						 e->cfg->handover_min_interval_ms;

				/* floor is in the future of `at`? push the deadline. */
				if ((uint32_t)(floor - at) < 0x80000000u && floor != at) {
					at = floor;
				}
			}
			e->demote_pending = true;
			e->demote_at_ms = at;
			e->demote_to = o->score;
		} else if (remappr_election_score_cmp(&o->score, &e->demote_to) > 0) {
			e->demote_to = o->score;
		}
		return REMAPPR_ELECT_ACT_NONE;
	}

	if (remappr_election_score_cmp(&o->score, &e->best) > 0) {
		e->best = o->score; /* someone stronger is in the race */
		return REMAPPR_ELECT_ACT_NONE;
	}
	if (e->state == REMAPPR_ELECT_CANDIDATE &&
	    remappr_election_score_cmp(&e->cfg->self, &o->score) > 0) {
		/* We beat this offer — reassert so the weaker candidate yields. */
		return REMAPPR_ELECT_ACT_BROADCAST_OFFER;
	}
	return REMAPPR_ELECT_ACT_NONE;
}

uint32_t remappr_election_rx_beacon(struct remappr_election *e,
				    const struct remappr_beacon *b,
				    uint32_t now_ms)
{
	if (e == NULL || e->cfg == NULL || b == NULL) {
		return REMAPPR_ELECT_ACT_NONE;
	}
	if (b->epoch < e->epoch) {
		return REMAPPR_ELECT_ACT_NONE; /* stale */
	}

	if (b->epoch > e->epoch) {
		bool was_main = (e->state == REMAPPR_ELECT_MAIN);

		e->epoch = b->epoch;
		e->main_id = b->root;
		e->last_hb_rx_ms = now_ms;
		e->state = REMAPPR_ELECT_FOLLOWER;
		e->demote_pending = false;
		return REMAPPR_ELECT_ACT_BECOME_FOLLOWER |
		       (was_main ? REMAPPR_ELECT_ACT_HID_RELEASE_ALL : 0u);
	}

	/* Equal epoch. */
	if (b->root == e->cfg->my_node_id) {
		return REMAPPR_ELECT_ACT_NONE; /* our own beacon */
	}
	e->main_id = b->root;
	e->last_hb_rx_ms = now_ms;
	if (e->state == REMAPPR_ELECT_CANDIDATE || e->state == REMAPPR_ELECT_IDLE) {
		e->state = REMAPPR_ELECT_FOLLOWER;
		return REMAPPR_ELECT_ACT_BECOME_FOLLOWER;
	}
	if (e->state == REMAPPR_ELECT_MAIN) {
		/* Two mains elected apart in one epoch: a beacon carries no score,
		 * so offer ours. The weaker of the two hands over (rx_offer). */
		return REMAPPR_ELECT_ACT_BROADCAST_OFFER;
	}
	return REMAPPR_ELECT_ACT_NONE;
}

uint32_t remappr_election_rx_heartbeat(struct remappr_election *e,
				       uint16_t epoch, uint32_t now_ms)
{
	if (e == NULL) {
		return REMAPPR_ELECT_ACT_NONE;
	}
	if (e->state == REMAPPR_ELECT_FOLLOWER && epoch >= e->epoch) {
		e->last_hb_rx_ms = now_ms;
	}
	return REMAPPR_ELECT_ACT_NONE;
}

uint32_t remappr_election_tick(struct remappr_election *e, uint32_t now_ms)
{
	if (e == NULL || e->cfg == NULL) {
		return REMAPPR_ELECT_ACT_NONE;
	}

	switch (e->state) {
	case REMAPPR_ELECT_CANDIDATE: {
		bool expired = (uint32_t)(now_ms - e->deadline_ms) < 0x80000000u;

		if (!expired) {
			break;
		}
		if (remappr_election_score_cmp(&e->cfg->self, &e->best) >= 0) {
			e->state = REMAPPR_ELECT_MAIN;
			e->main_id = e->cfg->my_node_id;
			e->last_hb_tx_ms = now_ms;
			return REMAPPR_ELECT_ACT_BECOME_MAIN |
			       REMAPPR_ELECT_ACT_FLOOD_BEACON |
			       REMAPPR_ELECT_ACT_SEND_HEARTBEAT;
		}
		e->state = REMAPPR_ELECT_FOLLOWER;
		e->last_hb_rx_ms = now_ms;
		return REMAPPR_ELECT_ACT_BECOME_FOLLOWER;
	}
	case REMAPPR_ELECT_MAIN:
		/* Graceful handover (§6): once the demotion delay elapses, hand the
		 * behavior state to the successor and go HID-silent — but never leave
		 * the host with stuck keys (mandatory all-keys-up). */
		if (e->demote_pending &&
		    (uint32_t)(now_ms - e->demote_at_ms) < 0x80000000u) {
			e->demote_pending = false;
			e->handed_over = true;
			e->last_handover_ms = now_ms;
			e->state = REMAPPR_ELECT_FOLLOWER;
			e->best = e->demote_to;
			e->last_hb_rx_ms = now_ms; /* grace before failover watch */
			return REMAPPR_ELECT_ACT_SEND_HANDOVER |
			       REMAPPR_ELECT_ACT_HID_RELEASE_ALL |
			       REMAPPR_ELECT_ACT_BECOME_FOLLOWER;
		}
		if ((uint32_t)(now_ms - e->last_hb_tx_ms) >= e->cfg->heartbeat_ms) {
			e->last_hb_tx_ms = now_ms;
			return REMAPPR_ELECT_ACT_SEND_HEARTBEAT;
		}
		break;
	case REMAPPR_ELECT_FOLLOWER: {
		uint32_t limit = e->cfg->heartbeat_ms *
				 (uint32_t)e->cfg->heartbeat_miss_limit;

		if ((uint32_t)(now_ms - e->last_hb_rx_ms) >= limit) {
			/* Main lost — start a fresh election (epoch+1) and reseed
			 * behavior state, releasing anything unaccounted for. */
			e->epoch++;
			e->state = REMAPPR_ELECT_CANDIDATE;
			e->best = e->cfg->self;
			e->main_id = e->cfg->my_node_id;
			e->deadline_ms = now_ms + e->cfg->t_elect_ms;
			return REMAPPR_ELECT_ACT_BROADCAST_OFFER |
			       REMAPPR_ELECT_ACT_SYNTHESIZE_RELEASES;
		}
		/* A follower with a host link of its own re-offers in the current
		 * epoch: a main it out-scores (one without a host link) hands over
		 * through the same-epoch demotion path, no link drop (§6). */
		if (e->cfg->challenge_ms != 0U &&
		    e->cfg->self.transport_class != REMAPPR_XPORT_NONE &&
		    (uint32_t)(now_ms - e->last_challenge_ms) >= e->cfg->challenge_ms) {
			e->last_challenge_ms = now_ms;
			return REMAPPR_ELECT_ACT_BROADCAST_OFFER;
		}
		break;
	}
	default:
		break;
	}
	return REMAPPR_ELECT_ACT_NONE;
}

enum remappr_election_state
remappr_election_state_get(const struct remappr_election *e)
{
	return (e != NULL) ? e->state : REMAPPR_ELECT_IDLE;
}

uint32_t remappr_election_role(const struct remappr_election *e)
{
	if (e == NULL) {
		return REMAPPR_ROLE_IDLE;
	}
	switch (e->state) {
	case REMAPPR_ELECT_MAIN:
		return REMAPPR_ROLE_CLUSTER_MAIN;
	case REMAPPR_ELECT_FOLLOWER:
		return REMAPPR_ROLE_FOLLOWER | REMAPPR_ROLE_ROUTER;
	default:
		return REMAPPR_ROLE_IDLE;
	}
}

uint16_t remappr_election_epoch(const struct remappr_election *e)
{
	return (e != NULL) ? e->epoch : 0;
}
