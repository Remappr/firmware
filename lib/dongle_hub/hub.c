/*
 * Dongle hub core (§15/§16/§17): the receiver brain. Pure logic over
 * radio_proto + radio_crypto; the glue owns the radio, USB and persistence.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/dongle_hub.h>

#include <string.h>

static bool pipe_valid(uint8_t pipe)
{
	return pipe >= REMAPPR_RADIO_PIPE_FIRST &&
	       pipe <= REMAPPR_RADIO_PIPE_LAST;
}

/* OR-merge every keyboard pipe's NKRO state into out[16] (§15, rule 8). */
static void kbd_merge(const struct remappr_hub *hub,
		      uint8_t out[REMAPPR_RADIO_KBD_PAYLOAD])
{
	memset(out, 0, REMAPPR_RADIO_KBD_PAYLOAD);
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		const struct remappr_hub_pipe *pp = &hub->pipe[p];

		if (!pp->kbd_any) {
			continue;
		}
		for (size_t i = 0; i < REMAPPR_RADIO_KBD_PAYLOAD; i++) {
			out[i] |= pp->kbd[i];
		}
	}
}

/* Re-merge and emit only when the merged report actually changed —
 * keepalives and repeats otherwise become duplicate USB reports. */
static int kbd_emit_if_changed(struct remappr_hub *hub,
			       struct remappr_hub_out *out)
{
	uint8_t merged[REMAPPR_RADIO_KBD_PAYLOAD];

	kbd_merge(hub, merged);
	if (memcmp(merged, hub->kbd_last, sizeof(merged)) == 0) {
		return 0;
	}
	memcpy(hub->kbd_last, merged, sizeof(merged));
	memcpy(out->kbd, merged, sizeof(merged));
	return REMAPPR_HUB_ACT_KBD_REPORT;
}

static void teardown_pipe_session(struct remappr_hub *hub, uint8_t pipe)
{
	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	if (pp->session_up) {
		remappr_session_reset(&pp->session);
		pp->session_up = false;
	}
}

int remappr_hub_init(struct remappr_hub *hub,
		     const struct remappr_hub_config *cfg,
		     const uint8_t *allowed, size_t allowed_count,
		     uint8_t map_count,
		     const struct remappr_hub_bond *bonds, size_t bond_count)
{
	if (hub == NULL || cfg == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	memset(hub, 0, sizeof(*hub));
	hub->cfg = *cfg;
	hub->pair_pipe = 0U;

	int err = remappr_chanmap_init(&hub->chanmap, &cfg->chan, allowed,
				       allowed_count, map_count);

	if (err != REMAPPR_RP_OK) {
		return err;
	}
	remappr_failsafe_init(&hub->failsafe, cfg->failsafe_us);

	for (size_t i = 0; bonds != NULL && i < bond_count; i++) {
		const struct remappr_hub_bond *b = &bonds[i];

		if (!pipe_valid(b->pipe) || hub->pipe[b->pipe].bonded) {
			return REMAPPR_RP_EINVAL;
		}

		struct remappr_hub_pipe *pp = &hub->pipe[b->pipe];

		pp->bonded = true;
		pp->device_type = b->device_type;
		memcpy(pp->ltk, b->ltk, REMAPPR_RADIO_LTK_LEN);
	}
	return REMAPPR_RP_OK;
}

void remappr_hub_reset(struct remappr_hub *hub)
{
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		teardown_pipe_session(hub, p);
	}
	remappr_pair_dgl_reset(&hub->pairing);
	memset(hub, 0, sizeof(*hub));
}

/* ---- pairing pipe (0) ------------------------------------------------------- */

/* Wrap a handshake payload into a full PAIR radio packet in out->tx. */
static int tx_pair(struct remappr_hub_out *out, uint8_t pipe,
		   const uint8_t *payload, int payload_len)
{
	if (payload_len < 0) {
		return payload_len;
	}

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				      (size_t)payload_len, out->tx,
				      sizeof(out->tx), NULL);

	if (len < 0) {
		return len;
	}
	out->tx_pipe = pipe;
	out->tx_len = (uint8_t)len;
	return REMAPPR_HUB_ACT_TX;
}

static int rx_pairing_pipe(struct remappr_hub *hub, const uint8_t *payload,
			   size_t len, struct remappr_hub_out *out)
{
	if (len < 1U) {
		return 0;
	}

	uint8_t op = payload[0];

	/* Window shut: pipe 0 traffic is ignored (§17) — EXCEPT a CONFIRM
	 * retransmit after we have already paired this window. The device's
	 * first PAIR_DONE was lost, so let the CONFIRM reach handle_confirm to
	 * replay the DONE rather than stranding the device in WAIT_DONE. */
	if (!hub->pair_window &&
	    !(op == REMAPPR_PAIR_OP_CONFIRM &&
	      hub->pairing.state == REMAPPR_PAIR_DGL_PAIRED)) {
		return 0;
	}

	uint8_t scratch[REMAPPR_RADIO_PAIR_MAX];

	if (op == REMAPPR_PAIR_OP_REQ) {
		/* A fresh REQ replaces any half-done exchange. */
		remappr_pair_dgl_reset(&hub->pairing);

		const struct remappr_pair_link link = {
			.pipe = hub->pair_pipe,
			.addr_base = {
				hub->cfg.addr_base[0], hub->cfg.addr_base[1],
				hub->cfg.addr_base[2], hub->cfg.addr_base[3],
			},
			.addr_prefix = hub->cfg.addr_prefix[hub->pair_pipe],
		};
		int n = remappr_pair_dgl_handle_req(&hub->pairing,
						    hub->cfg.proto_min,
						    hub->cfg.proto_max, &link,
						    payload, len, scratch,
						    sizeof(scratch));

		return tx_pair(out, REMAPPR_RADIO_PIPE_PAIRING, scratch, n);
	}

	if (op == REMAPPR_PAIR_OP_CONFIRM) {
		bool first =
			(hub->pairing.state == REMAPPR_PAIR_DGL_WAIT_CONFIRM);
		int n = remappr_pair_dgl_handle_confirm(&hub->pairing, payload,
							len, scratch,
							sizeof(scratch));

		if (n < 0) {
			return n;
		}

		int act = tx_pair(out, REMAPPR_RADIO_PIPE_PAIRING, scratch, n);

		if (act < 0) {
			return act;
		}
		if (!first) {
			/* DONE-replay for a lost first DONE: re-send it only —
			 * the bond is already installed, so no second store. */
			return act;
		}

		/* First CONFIRM: install the bond on the reserved pipe, hand it
		 * to the glue to persist, and shut the window (one device per
		 * button press, §17). The pairing FSM stays PAIRED so a lost
		 * DONE can be replayed above until the device acks by going
		 * quiet; the next pair-window reset clears it. */
		struct remappr_hub_pipe *pp = &hub->pipe[hub->pair_pipe];

		pp->bonded = true;
		pp->device_type = hub->pairing.device_type;
		memcpy(pp->ltk, hub->pairing.ltk, REMAPPR_RADIO_LTK_LEN);

		hub->bond_out.pipe = hub->pair_pipe;
		hub->bond_out.device_type = pp->device_type;
		memcpy(hub->bond_out.ltk, pp->ltk, REMAPPR_RADIO_LTK_LEN);
		out->bond = &hub->bond_out;

		hub->pair_window = false;

		return act | REMAPPR_HUB_ACT_BOND_STORE;
	}

	return REMAPPR_RP_EBADTYPE;
}

/* ---- bonded pipes (1..7) ----------------------------------------------------- */

static int rx_session_handshake(struct remappr_hub *hub, uint8_t pipe,
				const uint8_t *payload, size_t len,
				struct remappr_hub_out *out)
{
	struct remappr_hub_pipe *pp = &hub->pipe[pipe];
	uint8_t scratch[REMAPPR_RADIO_PAIR_MAX];

	if (len < 1U || payload[0] != REMAPPR_PAIR_OP_SESSION_REQ) {
		return REMAPPR_RP_EBADTYPE;
	}

	/* remappr_session_dgl_handle_req resets the old session itself —
	 * a resume replaces it outright (§17). */
	int n = remappr_session_dgl_handle_req(&pp->session, pp->ltk, payload,
					       len, scratch, sizeof(scratch));

	if (n < 0) {
		return n;
	}
	pp->session_up = true;
	return tx_pair(out, pipe, scratch, n);
}

static int route_input(struct remappr_hub *hub, uint8_t pipe,
		       const struct remappr_radio_view *v,
		       const uint8_t *payload, struct remappr_hub_out *out)
{
	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	switch (v->report) {
	case REMAPPR_RADIO_REPORT_KBD_STATE:
		memcpy(pp->kbd, payload, REMAPPR_RADIO_KBD_PAYLOAD);
		pp->kbd_any = true;
		return kbd_emit_if_changed(hub, out);

	case REMAPPR_RADIO_REPORT_MOUSE:
		if (remappr_radio_mouse_decode(payload, &out->mouse) !=
		    REMAPPR_RP_OK) {
			return REMAPPR_RP_EINVAL;
		}
		return REMAPPR_HUB_ACT_MOUSE_REPORT;

	case REMAPPR_RADIO_REPORT_CONSUMER:
		out->consumer = (uint16_t)payload[0] |
				((uint16_t)payload[1] << 8);
		hub->consumer_pipe = (out->consumer != 0U) ? pipe : 0U;
		return REMAPPR_HUB_ACT_CONSUMER;

	case REMAPPR_RADIO_REPORT_SYSTEM:
		out->system = payload[0];
		hub->system_pipe = (out->system != 0U) ? pipe : 0U;
		return REMAPPR_HUB_ACT_SYSTEM;

	default:
		return REMAPPR_RP_EBADTYPE;
	}
}

int remappr_hub_rx(struct remappr_hub *hub, uint8_t pipe,
		   const uint8_t *data, size_t len,
		   uint32_t now_ms, uint32_t now_us,
		   struct remappr_hub_out *out)
{
	if (hub == NULL || data == NULL || out == NULL ||
	    pipe > REMAPPR_RADIO_PIPE_LAST) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));

	struct remappr_radio_view v;
	int err = remappr_radio_parse(data, len, &v);

	if (err != REMAPPR_RP_OK) {
		return err;
	}

	/* Pipe 0 carries ONLY pairing traffic (§15 pipe map). */
	if (pipe == REMAPPR_RADIO_PIPE_PAIRING) {
		if (v.report != REMAPPR_RADIO_REPORT_PAIR) {
			return REMAPPR_RP_EBADTYPE;
		}
		return rx_pairing_pipe(hub, &data[v.payload_off],
				       v.payload_len, out);
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	if (!pp->bonded) {
		return REMAPPR_RP_EINVAL; /* traffic on an unbonded pipe */
	}

	/* Any frame from a bonded device is liveness + an ACK-bitmap bit —
	 * even one that fails to open (the radio got it; crypto state is a
	 * separate problem with its own §17 policy). */
	remappr_failsafe_rx(&hub->failsafe, pipe, now_us);
	pp->acked = true;

	if (v.report == REMAPPR_RADIO_REPORT_PAIR) {
		return rx_session_handshake(hub, pipe, &data[v.payload_off],
					    v.payload_len, out);
	}

	if (!pp->session_up) {
		return REMAPPR_RP_EINVAL; /* input before session resume */
	}

	enum remappr_session_class cls =
		(v.report == REMAPPR_RADIO_REPORT_CTRL)
			? REMAPPR_SESSION_CTRL
			: REMAPPR_SESSION_INPUT;
	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	bool drop = false;

	memcpy(buf, data, len);
	err = remappr_session_open(&pp->session, cls, buf, len, &v, now_ms,
				   &drop);
	if (err == REMAPPR_RC_EREPLAY) {
		return 0; /* benign duplicate (ESB retransmit) */
	}
	if (err != REMAPPR_RC_OK) {
		if (drop) {
			/* §17 abuse limit: kill the session; the device must
			 * resume (2 packets) to talk again. */
			teardown_pipe_session(hub, pipe);
			out->drop_pipe = pipe;
			return REMAPPR_HUB_ACT_LINK_DROP;
		}
		return err;
	}

	if (cls == REMAPPR_SESSION_CTRL) {
		memcpy(hub->ctrl_buf, &buf[v.payload_off], v.payload_len);
		out->ctrl = hub->ctrl_buf;
		out->ctrl_len = (uint8_t)v.payload_len;
		out->ctrl_pipe = pipe;
		return REMAPPR_HUB_ACT_CTRL_RX;
	}
	return route_input(hub, pipe, &v, &buf[v.payload_off], out);
}

int remappr_hub_tick(struct remappr_hub *hub, uint32_t now_us,
		     struct remappr_hub_out *out)
{
	if (hub == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));

	uint8_t expired = remappr_failsafe_tick(&hub->failsafe, now_us);

	if (expired == 0U) {
		return 0;
	}

	int actions = 0;

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if ((expired & (1U << p)) == 0U) {
			continue;
		}

		struct remappr_hub_pipe *pp = &hub->pipe[p];

		/* All-keys-up for the dead link (§15): drop its keyboard
		 * contribution and release a held consumer/system usage. */
		memset(pp->kbd, 0, sizeof(pp->kbd));
		pp->kbd_any = false;
		if (hub->consumer_pipe == p) {
			hub->consumer_pipe = 0U;
			out->consumer = 0U;
			actions |= REMAPPR_HUB_ACT_CONSUMER;
		}
		if (hub->system_pipe == p) {
			hub->system_pipe = 0U;
			out->system = 0U;
			actions |= REMAPPR_HUB_ACT_SYSTEM;
		}
	}
	actions |= kbd_emit_if_changed(hub, out);
	return actions;
}

int remappr_hub_beacon(struct remappr_hub *hub, uint32_t epoch_us,
		       uint8_t *buf, size_t cap)
{
	if (hub == NULL || buf == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_radio_beacon b = {
		.flags = hub->pair_window ? REMAPPR_RADIO_BEACON_PAIR_OPEN : 0U,
		.epoch_us = epoch_us,
	};

	remappr_chanmap_fill_beacon(&hub->chanmap, &b);
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if (hub->pipe[p].acked) {
			b.ack_bitmap |= (uint8_t)(1U << p);
			hub->pipe[p].acked = false;
		}
	}
	return remappr_radio_beacon_encode(&b, buf, cap);
}

uint8_t remappr_hub_channel(const struct remappr_hub *hub,
			    uint32_t period_index)
{
	return remappr_chanmap_channel_for(&hub->chanmap, period_index);
}

bool remappr_hub_channel_result(struct remappr_hub *hub, uint8_t channel,
				bool ok)
{
	return remappr_chanmap_record(&hub->chanmap, channel, ok);
}

int remappr_hub_pair_window(struct remappr_hub *hub, bool open)
{
	if (hub == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	remappr_pair_dgl_reset(&hub->pairing);
	if (!open) {
		hub->pair_window = false;
		return REMAPPR_RP_OK;
	}

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if (!hub->pipe[p].bonded) {
			hub->pair_window = true;
			hub->pair_pipe = p;
			return p;
		}
	}
	return REMAPPR_RP_EINVAL; /* all 7 bonds taken (§15 documented limit) */
}

int remappr_hub_unbond(struct remappr_hub *hub, uint8_t pipe)
{
	if (hub == NULL || !pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	teardown_pipe_session(hub, pipe);
	remappr_failsafe_clear(&hub->failsafe, pipe);
	memset(pp, 0, sizeof(*pp));
	return REMAPPR_RP_OK;
}
