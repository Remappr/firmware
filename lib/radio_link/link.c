/*
 * Device-side 2.4 GHz link core (§15/§16/§17): the transmitter brain. Pure
 * logic over radio_proto + radio_crypto; the glue owns the radio and the
 * bond persistence.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/radio_link.h>

#include <string.h>

/* ---- small helpers ----------------------------------------------------------- */

static uint32_t period_of(const struct remappr_link *link)
{
	return remappr_tdma_period_us(&link->cfg.tdma);
}

static uint32_t epoch_at(const struct remappr_link *link, uint32_t local_us)
{
	return local_us + link->epoch_offset;
}

/* True when @p epoch_now currently sits inside an @p owner tick. The service
 * thread is woken on the first kernel tick at-or-after a slot boundary, so its
 * epoch lands a few µs PAST the grid point — an exact "next_slot == epoch" test
 * (which the unit tests satisfy by feeding perfectly aligned timestamps) never
 * matches on real hardware, where now_us() floors to the ~30 µs kernel tick.
 * Accept the whole tick window instead; the jitter is far below one tick. */
static bool in_owner_slot(const struct remappr_link *link, uint32_t epoch_now,
			  enum remappr_tdma_owner owner)
{
	const struct remappr_tdma_config *cfg = &link->cfg.tdma;
	uint8_t tick = (uint8_t)((epoch_now / cfg->tick_us) % cfg->ticks);

	return remappr_tdma_owner_of(cfg, tick) == owner;
}

static uint8_t channel_for_epoch(const struct remappr_link *link,
				 uint32_t epoch_us)
{
	/* §16: the channel advances once per REMAPPR_RADIO_HOP_PERIODS-period
	 * dwell, not every period — the dongle holds each channel for the dwell
	 * (it can only re-tune cheaply when it beacons), so the device must
	 * predict the same dwell channel from the map + epoch. */
	uint32_t dwell = period_of(link) * REMAPPR_RADIO_HOP_PERIODS;
	uint32_t idx = (epoch_us / dwell) % link->map_count;

	return link->map[idx];
}

/*
 * Beacon-window math (§16): the dongle hops once per beacon PERIOD, and the
 * period boundaries are the beacon instants — which need not coincide with
 * the epoch grid's tick 0 (the dongle glue seeds its epoch independently of
 * its beacon timer). Anchor every window calculation at the last beacon's
 * own epoch stamp, never at epoch zero.
 */
static uint32_t cur_window_epoch(const struct remappr_link *link,
				 uint32_t epoch_now)
{
	uint32_t since = epoch_now - link->beacon_epoch;

	return link->beacon_epoch + (since / period_of(link)) * period_of(link);
}

static uint8_t window_channel(const struct remappr_link *link,
			      uint32_t epoch_now)
{
	return channel_for_epoch(link, cur_window_epoch(link, epoch_now));
}

static enum remappr_tdma_owner input_owner(const struct remappr_link *link)
{
	return (link->cfg.device_type == REMAPPR_RADIO_DEV_MOUSE)
		       ? REMAPPR_TDMA_MOUSE
		       : REMAPPR_TDMA_KEYBOARD;
}

static int set_state(struct remappr_link *link, enum remappr_link_state s)
{
	if (link->state == s) {
		return 0;
	}
	link->state = s;
	return REMAPPR_LINK_ACT_STATE;
}

static int emit_listen(struct remappr_link *link, struct remappr_link_out *out,
		       uint8_t channel)
{
	if (link->listen_any && link->listen_last == channel) {
		return 0;
	}
	link->listen_any = true;
	link->listen_last = channel;
	out->listen_channel = channel;
	return REMAPPR_LINK_ACT_LISTEN;
}

/* Queue a handshake payload as a PAIR frame for the next contention slot. */
static int queue_handshake(struct remappr_link *link, uint8_t pipe,
			   const uint8_t *payload, int payload_len)
{
	if (payload_len < 0) {
		return payload_len;
	}

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				      (size_t)payload_len, link->pend,
				      sizeof(link->pend), NULL);

	if (len < 0) {
		return len;
	}
	link->pend_len = (uint8_t)len;
	link->pend_pipe = pipe;
	link->pend_sent = false;
	return REMAPPR_RP_OK;
}

static void clear_handshake(struct remappr_link *link)
{
	link->pend_len = 0U;
	link->pend_sent = false;
}

/* (Re-)issue the handshake frame the current state owes: PAIR_REQ while
 * pairing is armed, SESSION_REQ while resuming. Fresh crypto each time —
 * a retry is a new exchange, not a byte-replay. */
static int issue_handshake(struct remappr_link *link)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	int n;

	if (link->state == REMAPPR_LINK_UNPAIRED && link->want_pair) {
		remappr_pair_dev_reset(&link->pair);
		n = remappr_pair_dev_start(&link->pair, link->cfg.device_type,
					   link->cfg.proto_min,
					   link->cfg.proto_max, payload,
					   sizeof(payload));
		return queue_handshake(link, REMAPPR_RADIO_PIPE_PAIRING,
				       payload, n);
	}

	if (link->state == REMAPPR_LINK_SESSION) {
		n = remappr_session_dev_start(&link->session, payload,
					      sizeof(payload));
		return queue_handshake(link, link->bond.link.pipe, payload, n);
	}

	return REMAPPR_RP_OK;
}

/* ---- lifecycle ----------------------------------------------------------------- */

int remappr_link_init(struct remappr_link *link,
		      const struct remappr_link_config *cfg,
		      const struct remappr_link_bond *bond)
{
	if (link == NULL || cfg == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	memset(link, 0, sizeof(*link));
	link->cfg = *cfg;

	if (link->cfg.tdma.tick_us == 0U) {
		link->cfg.tdma = remappr_tdma_default;
	}
	if (remappr_tdma_validate(&link->cfg.tdma) != REMAPPR_RP_OK) {
		return REMAPPR_RP_EINVAL;
	}
	if (link->cfg.kbd_tx.repeats == 0U) {
		link->cfg.kbd_tx.repeats = REMAPPR_RADIO_KBD_REPEATS_DEFAULT;
	}
	if (link->cfg.kbd_tx.keepalive_us == 0U) {
		link->cfg.kbd_tx.keepalive_us =
			REMAPPR_RADIO_KEEPALIVE_US_DEFAULT;
	}
	if (link->cfg.beacon_loss_us == 0U) {
		link->cfg.beacon_loss_us = REMAPPR_LINK_BEACON_LOSS_US_DEFAULT;
	}
	if (link->cfg.retry_periods == 0U) {
		link->cfg.retry_periods = REMAPPR_LINK_RETRY_PERIODS_DEFAULT;
	}
	if (link->cfg.input_repeats == 0U) {
		link->cfg.input_repeats = REMAPPR_LINK_INPUT_REPEATS_DEFAULT;
	}

	/* The policy keeps a POINTER to its config — point it at our copy. */
	remappr_kbd_tx_init(&link->kbd_tx, &link->cfg.kbd_tx);

	if (bond != NULL) {
		link->bond = *bond;
		link->bonded = true;
		link->state = REMAPPR_LINK_SEARCHING;
	}
	return REMAPPR_RP_OK;
}

void remappr_link_reset(struct remappr_link *link)
{
	remappr_pair_dev_reset(&link->pair);
	remappr_session_reset(&link->session);
	memset(link, 0, sizeof(*link));
}

enum remappr_link_state remappr_link_state_get(const struct remappr_link *link)
{
	return link->state;
}

uint16_t remappr_link_self_short_id(const struct remappr_link *link)
{
	return (link != NULL && link->bonded) ? link->bond.short_id : 0U;
}

int remappr_link_pair_start(struct remappr_link *link, bool arm)
{
	if (link == NULL || link->bonded) {
		return REMAPPR_RP_EINVAL;
	}

	link->want_pair = arm;
	if (!arm) {
		remappr_pair_dev_reset(&link->pair);
		clear_handshake(link);
	}
	return REMAPPR_RP_OK;
}

/* ---- RX ------------------------------------------------------------------------- */

static int rx_beacon(struct remappr_link *link, const uint8_t *data,
		     size_t len, uint32_t now_us, struct remappr_link_out *out)
{
	struct remappr_radio_beacon b;
	int err = remappr_radio_beacon_decode(data, len, &b);

	if (err != REMAPPR_RP_OK) {
		return err;
	}

	/* Anchor + hop-map adoption (§16: devices never negotiate). */
	link->epoch_offset = b.epoch_us - now_us;
	link->last_beacon_us = now_us;
	link->beacon_epoch = b.epoch_us;
	link->synced = true;
	link->scan_active = false;
	memcpy(link->map, b.channels, sizeof(link->map));
	link->map_count = b.ch_count;
	link->map_gen = b.map_gen;
	if (link->bonded) {
		link->acked = (b.ack_bitmap &
			       (uint8_t)(1U << link->bond.link.pipe)) != 0U;
	}

	int acts = 0;

	/* Coming out of the channel hunt: a bonded device owes a session
	 * resume before any input may flow (§17). */
	if (link->state == REMAPPR_LINK_SEARCHING) {
		acts |= set_state(link, REMAPPR_LINK_SESSION);
		err = issue_handshake(link);
		if (err < 0) {
			return err;
		}
	}

	/* Armed TOFU + open window -> kick off pairing (§17). */
	if (link->state == REMAPPR_LINK_UNPAIRED && link->want_pair &&
	    (b.flags & REMAPPR_RADIO_BEACON_PAIR_OPEN) != 0U &&
	    link->pair.state == REMAPPR_PAIR_DEV_IDLE) {
		err = issue_handshake(link);
		if (err < 0) {
			return err;
		}
	}

	/* Follow the hop: listen where the NEXT beacon will be. */
	acts |= emit_listen(link, out,
			    channel_for_epoch(link,
					      b.epoch_us + period_of(link)));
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
		return queue_handshake(link, REMAPPR_RADIO_PIPE_PAIRING,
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
			   set_state(link, REMAPPR_LINK_SESSION);

		clear_handshake(link);
		err = issue_handshake(link);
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
		clear_handshake(link);

		/* Push the current full keyboard state once linked — the
		 * dongle starts from nothing after a resume (§15). */
		remappr_kbd_tx_change(&link->kbd_tx);
		return set_state(link, REMAPPR_LINK_LINKED);
	}

	default:
		return REMAPPR_RP_EBADTYPE;
	}
}

/* Open a sealed downlink CTRL frame (RUCP §6 relay leg): the dongle forwarded an
 * app->node control frame as a CTRL report on our bonded pipe. Decrypt under the
 * session (CTRL class, peer = DONGLE) and hand the plaintext 0xE2 frame to the
 * glue. A §17 abuse trip drops the session and re-arms a resume. */
static int rx_ctrl(struct remappr_link *link, const uint8_t *data, size_t len,
		   const struct remappr_radio_view *v, uint32_t now_us,
		   struct remappr_link_out *out)
{
	if (link->state != REMAPPR_LINK_LINKED || !link->session.established) {
		return REMAPPR_RP_EINVAL; /* CTRL before a session is up */
	}
	if (len > REMAPPR_RADIO_PKT_MAX) {
		return REMAPPR_RP_ETOOLONG;
	}

	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	bool drop = false;

	memcpy(buf, data, len);
	int err = remappr_session_open(&link->session, REMAPPR_SESSION_CTRL, buf,
				       len, v, now_us / 1000U, &drop);

	if (err == REMAPPR_RC_EREPLAY) {
		return REMAPPR_RP_OK; /* benign duplicate (ESB retransmit) */
	}
	if (err != REMAPPR_RC_OK) {
		if (drop) {
			/* §17 abuse limit: tear the session down and resume, just
			 * like the rekey path — the dongle re-establishes on its
			 * next downlink. */
			remappr_session_reset(&link->session);
			int acts = set_state(link, REMAPPR_LINK_SESSION);
			int e2 = issue_handshake(link);

			if (e2 < 0) {
				return e2;
			}
			return acts;
		}
		return err;
	}
	if (v->payload_len > sizeof(out->ctrl)) {
		return REMAPPR_RP_ETOOLONG; /* cannot happen: CTRL cap == ctrl[] */
	}
	memcpy(out->ctrl, &buf[v->payload_off], v->payload_len);
	out->ctrl_len = (uint8_t)v->payload_len;
	return REMAPPR_LINK_ACT_CTRL_RX;
}

int remappr_link_rx(struct remappr_link *link, const uint8_t *data, size_t len,
		    uint32_t now_us, struct remappr_link_out *out)
{
	if (link == NULL || data == NULL || out == NULL || len == 0U) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));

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
	if (v.report != REMAPPR_RADIO_REPORT_PAIR) {
		return REMAPPR_RP_EBADTYPE;
	}
	return rx_handshake(link, &data[v.payload_off], v.payload_len, out);
}

int remappr_link_send_ctrl(struct remappr_link *link, const uint8_t *frame,
			   size_t len, uint32_t now_us,
			   struct remappr_link_out *out)
{
	if (link == NULL || frame == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (link->state != REMAPPR_LINK_LINKED || !link->session.established) {
		return REMAPPR_RP_EINVAL; /* nothing to seal toward */
	}
	if (len == 0U || len > REMAPPR_RADIO_CTRL_MAX) {
		return REMAPPR_RP_ETOOLONG; /* §6.2 CTRL payload cap */
	}
	memset(out, 0, sizeof(*out));

	struct remappr_radio_view v;
	/* The 0xE2 reply rides verbatim as the CTRL payload — no extra header (§6.2). */
	int blen = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 0, frame, len,
				       out->tx, sizeof(out->tx), &v);

	if (blen < 0) {
		return blen;
	}
	int err = remappr_session_seal(&link->session, REMAPPR_SESSION_CTRL,
				       out->tx, (size_t)blen, &v);

	if (err != REMAPPR_RC_OK) {
		return err;
	}
	out->tx_len = (uint8_t)blen;
	out->tx_pipe = link->bond.link.pipe;
	out->tx_channel = window_channel(link, epoch_at(link, now_us));
	return REMAPPR_LINK_ACT_TX;
}

void remappr_link_tx_acked(struct remappr_link *link, uint32_t now_us)
{
	if (link == NULL) {
		return;
	}
	/* A HW-ACKed bonded uplink proves the dongle's PRX heard us right now —
	 * the same liveness fact a beacon carries — so refresh the supervision
	 * anchor. Gated on LINKED+synced so it can only EXTEND a healthy window,
	 * never fabricate sync; a dead dongle never ACKs, so beacon-loss still
	 * trips at beacon_loss_us (see remappr_link_service supervision). */
	if (link->state == REMAPPR_LINK_LINKED && link->synced) {
		link->last_beacon_us = now_us;
	}
}

/* ---- input ------------------------------------------------------------------------ */

int remappr_link_input_kbd(struct remappr_link *link,
			   const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	if (link == NULL || nkro == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (memcmp(link->kbd, nkro, REMAPPR_RADIO_KBD_PAYLOAD) == 0) {
		return REMAPPR_RP_OK;
	}
	memcpy(link->kbd, nkro, REMAPPR_RADIO_KBD_PAYLOAD);
	remappr_kbd_tx_change(&link->kbd_tx);
	return REMAPPR_RP_OK;
}

static int16_t sat16(int32_t v)
{
	return (int16_t)((v > INT16_MAX) ? INT16_MAX
					 : (v < INT16_MIN) ? INT16_MIN : v);
}

static int8_t sat8(int32_t v)
{
	return (int8_t)((v > INT8_MAX) ? INT8_MAX
				       : (v < INT8_MIN) ? INT8_MIN : v);
}

int remappr_link_input_mouse(struct remappr_link *link,
			     const struct remappr_radio_mouse *m)
{
	if (link == NULL || m == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_radio_mouse *acc = &link->mouse_acc;

	acc->buttons = m->buttons;
	acc->dx = sat16((int32_t)acc->dx + m->dx);
	acc->dy = sat16((int32_t)acc->dy + m->dy);
	acc->wheel = sat8((int32_t)acc->wheel + m->wheel);
	acc->hwheel = sat8((int32_t)acc->hwheel + m->hwheel);
	link->mouse_pending = true;
	return REMAPPR_RP_OK;
}

int remappr_link_input_consumer(struct remappr_link *link, uint16_t usage)
{
	if (link == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	link->consumer = usage;
	link->consumer_reps = link->cfg.input_repeats;
	return REMAPPR_RP_OK;
}

int remappr_link_input_system(struct remappr_link *link, uint8_t usage)
{
	if (link == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	link->system = usage;
	link->system_reps = link->cfg.input_repeats;
	return REMAPPR_RP_OK;
}

/* ---- transmit path ------------------------------------------------------------------ */

static bool input_due(const struct remappr_link *link, uint32_t now_us)
{
	return remappr_kbd_tx_due(&link->kbd_tx, now_us) ||
	       link->consumer_reps > 0U || link->system_reps > 0U ||
	       link->mouse_pending;
}

/* Build + seal + emit one input frame (priority: kbd > consumer > system >
 * mouse) and advance its repeat bookkeeping. */
static int tx_input(struct remappr_link *link, uint32_t now_us,
		    struct remappr_link_out *out)
{
	uint8_t payload[REMAPPR_RADIO_KBD_PAYLOAD];
	struct remappr_radio_view v;
	uint8_t report;
	const uint8_t *p;
	size_t plen;

	if (remappr_kbd_tx_due(&link->kbd_tx, now_us)) {
		report = REMAPPR_RADIO_REPORT_KBD_STATE;
		p = link->kbd;
		plen = REMAPPR_RADIO_KBD_PAYLOAD;
	} else if (link->consumer_reps > 0U) {
		report = REMAPPR_RADIO_REPORT_CONSUMER;
		payload[0] = (uint8_t)(link->consumer & 0xFFU);
		payload[1] = (uint8_t)(link->consumer >> 8);
		p = payload;
		plen = REMAPPR_RADIO_CONSUMER_PAYLOAD;
	} else if (link->system_reps > 0U) {
		report = REMAPPR_RADIO_REPORT_SYSTEM;
		payload[0] = link->system;
		p = payload;
		plen = REMAPPR_RADIO_SYSTEM_PAYLOAD;
	} else {
		report = REMAPPR_RADIO_REPORT_MOUSE;
		if (remappr_radio_mouse_encode(&link->mouse_acc, payload) !=
		    REMAPPR_RP_OK) {
			return REMAPPR_RP_EINVAL;
		}
		p = payload;
		plen = REMAPPR_RADIO_MOUSE_PAYLOAD;
	}

	int len = remappr_radio_build(report, 0, p, plen, out->tx,
				      sizeof(out->tx), &v);

	if (len < 0) {
		return len;
	}

	int err = remappr_session_seal(&link->session, REMAPPR_SESSION_INPUT,
				       out->tx, (size_t)len, &v);

	if (err != REMAPPR_RC_OK) {
		return err;
	}

	switch (report) {
	case REMAPPR_RADIO_REPORT_KBD_STATE:
		remappr_kbd_tx_sent(&link->kbd_tx, now_us);
		break;
	case REMAPPR_RADIO_REPORT_CONSUMER:
		link->consumer_reps--;
		break;
	case REMAPPR_RADIO_REPORT_SYSTEM:
		link->system_reps--;
		break;
	default: /* mouse: deltas flushed */
		memset(&link->mouse_acc, 0, sizeof(link->mouse_acc));
		link->mouse_pending = false;
		break;
	}

	out->tx_len = (uint8_t)len;
	out->tx_pipe = link->bond.link.pipe;
	out->tx_channel = window_channel(link, epoch_at(link, now_us));
	return REMAPPR_LINK_ACT_TX;
}

/* The §15 scan policy while unsynced: dwell on each candidate channel for a
 * couple of beacon periods. A stale hop map is the best guess; a factory-new
 * device sweeps the whole band. */
static int service_unsynced(struct remappr_link *link, uint32_t now_us,
			    struct remappr_link_out *out)
{
	if (!link->bonded && !link->want_pair) {
		return 0; /* nothing to look for */
	}

	if (link->scan_active &&
	    (uint32_t)(now_us - link->scan_until_us) >= 0x80000000U) {
		return 0; /* still dwelling (until is in the future) */
	}

	uint8_t channel;

	if (link->map_count > 0U) {
		link->scan_index = (uint8_t)((link->scan_index + 1U) %
					     link->map_count);
		channel = link->map[link->scan_index];
	} else {
		link->scan_index = (uint8_t)((link->scan_index + 1U) %
					     (REMAPPR_RADIO_CHANNEL_MAX + 1U));
		channel = link->scan_index;
	}

	link->scan_active = true;
	link->scan_until_us = now_us + REMAPPR_LINK_SCAN_DWELL_PERIODS *
					       period_of(link);
	return emit_listen(link, out, channel);
}

int remappr_link_service(struct remappr_link *link, uint32_t now_us,
			 struct remappr_link_out *out)
{
	if (link == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));

	int acts = 0;

	/* Beacon supervision (§15): silence -> back to the channel hunt.
	 * The session is torn by re-establishment, not here — the dongle's
	 * failsafe already released our keys. */
	if (link->synced &&
	    (uint32_t)(now_us - link->last_beacon_us) >=
		    link->cfg.beacon_loss_us) {
		link->synced = false;
		clear_handshake(link);
		if (link->bonded) {
			acts |= set_state(link, REMAPPR_LINK_SEARCHING);
		} else {
			remappr_pair_dev_reset(&link->pair);
		}
	}

	if (!link->synced) {
		return acts | service_unsynced(link, now_us, out);
	}

	uint32_t epoch_now = epoch_at(link, now_us);

	/* Handshake retry: the §15 contention slot is best-effort, so a lost
	 * REQ/RSP/CONFIRM must not strand the FSM. RE-TRANSMIT the in-flight
	 * frame rather than re-deriving fresh crypto: the dongle re-keys its
	 * pairing side on every new REQ, so re-keying on each retry restarts
	 * the dongle mid-exchange and an already-sent CONFIRM never matches its
	 * transcript — the bond never completes. Only a genuinely failed
	 * exchange starts fresh. */
	if (link->pend_len > 0U && link->pend_sent &&
	    (uint32_t)(now_us - link->pend_sent_us) >=
		    link->cfg.retry_periods * period_of(link)) {
		if (link->state == REMAPPR_LINK_UNPAIRED &&
		    link->pair.state == REMAPPR_PAIR_DEV_WAIT_DONE) {
			/* CONFIRM already sent — just re-transmit it. Re-keying
			 * (a fresh REQ) here restarts the dongle's exchange, so
			 * the in-flight CONFIRM would never match its transcript
			 * and the bond would never complete. */
			link->pend_sent = false;
		} else {
			/* REQ / SESSION_REQ stage: re-derive a fresh exchange.
			 * The dongle replay-drops an identical REQ, so resending
			 * the same bytes yields no RSP. */
			int err = issue_handshake(link);

			if (err < 0) {
				return err;
			}
		}
	}

	/* Rekey threshold (§17): re-run session establishment. */
	if (link->state == REMAPPR_LINK_LINKED &&
	    remappr_session_needs_rekey(&link->session)) {
		acts |= set_state(link, REMAPPR_LINK_SESSION);

		int err = issue_handshake(link);

		if (err < 0) {
			return err;
		}
	}

	/* At most one transmission per call (§15 slot discipline). The owner of
	 * the slot we currently sit in gates the TX — see in_owner_slot() for why
	 * a "next slot starts exactly now" test cannot work on real hardware. */
	if (link->pend_len > 0U && !link->pend_sent) {
		if (in_owner_slot(link, epoch_now, REMAPPR_TDMA_CONTENTION)) {
			memcpy(out->tx, link->pend, link->pend_len);
			out->tx_len = link->pend_len;
			out->tx_pipe = link->pend_pipe;
			out->tx_channel = window_channel(link, epoch_now);
			link->pend_sent = true;
			link->pend_sent_us = now_us;
			acts |= REMAPPR_LINK_ACT_TX;
		}
	} else if (link->state == REMAPPR_LINK_LINKED &&
		   input_due(link, now_us)) {
		if (in_owner_slot(link, epoch_now, input_owner(link))) {
			int r = tx_input(link, now_us, out);

			if (r < 0) {
				return r;
			}
			acts |= r;
		}
	}

	/* Keep listening where the next beacon will be. */
	acts |= emit_listen(link, out,
			    channel_for_epoch(link,
					      cur_window_epoch(link, epoch_now) +
						      period_of(link)));
	return acts;
}

/* Earliest local time of the next epoch-grid slot for @p owner strictly
 * after a TX we may have just done at @p now (so callers never spin). */
static uint32_t next_slot_local(const struct remappr_link *link,
				enum remappr_tdma_owner owner,
				uint32_t now_us, bool include_now)
{
	uint32_t epoch_now = epoch_at(link, now_us);
	uint32_t from = include_now ? epoch_now : epoch_now + 1U;
	uint32_t slot = 0;

	(void)remappr_tdma_next_slot(&link->cfg.tdma, owner, from, &slot);
	return slot - link->epoch_offset;
}

static uint32_t earlier(uint32_t now_us, uint32_t a, uint32_t b)
{
	/* Both are "at or after now": compare by distance from now, so the
	 * u32 wrap cannot invert the order. */
	return (a - now_us) <= (b - now_us) ? a : b;
}

int remappr_link_next_wakeup(const struct remappr_link *link, uint32_t now_us,
			     uint32_t *at_us)
{
	if (link == NULL || at_us == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	if (!link->synced) {
		if (!link->bonded && !link->want_pair) {
			*at_us = now_us + period_of(link); /* idle poll */
		} else if (link->scan_active) {
			*at_us = link->scan_until_us;
		} else {
			*at_us = now_us; /* start scanning immediately */
		}
		return REMAPPR_RP_OK;
	}

	/* Always wake for the next beacon (one beacon period past the current
	 * beacon WINDOW — beacons need not sit on the epoch grid) and for the
	 * loss deadline. */
	uint32_t nb_epoch = cur_window_epoch(link, epoch_at(link, now_us)) +
			    period_of(link);
	uint32_t at = nb_epoch - link->epoch_offset;

	at = earlier(now_us, at,
		     link->last_beacon_us + link->cfg.beacon_loss_us);

	if (link->pend_len > 0U) {
		uint32_t t = link->pend_sent
				     ? link->pend_sent_us +
					       link->cfg.retry_periods *
						       period_of(link)
				     : next_slot_local(link,
						       REMAPPR_TDMA_CONTENTION,
						       now_us, true);

		at = earlier(now_us, at, t);
	}

	if (link->state == REMAPPR_LINK_LINKED) {
		const struct remappr_kbd_tx *kt = &link->kbd_tx;
		bool due_now = input_due(link, now_us);
		bool keepalive_later = !due_now && kt->ever_sent;

		if (due_now) {
			/* Strictly after now: a repeat owed right after a TX
			 * must take the NEXT slot, not re-fire in this one. */
			at = earlier(now_us, at,
				     next_slot_local(link, input_owner(link),
						     now_us, false));
		} else if (keepalive_later) {
			uint32_t ka = kt->last_tx_us +
				      link->cfg.kbd_tx.keepalive_us;
			uint32_t slot = next_slot_local(link,
							input_owner(link), ka,
							true);

			at = earlier(now_us, at, slot);
		}
	}

	*at_us = at;
	return REMAPPR_RP_OK;
}
