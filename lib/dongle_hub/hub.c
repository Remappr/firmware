/*
 * Dongle hub core (§15/§16/§17): the receiver brain. Pure logic over
 * radio_proto + radio_crypto; the glue owns the radio, USB and persistence.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/dongle_hub.h>
#include <remappr/crypto_core.h> /* remappr_crypto_zeroize (bond LTK wipe) */

#include <string.h>

#include "hub_internal.h"

bool hub_pipe_valid(uint8_t pipe)
{
	return pipe >= REMAPPR_RADIO_PIPE_FIRST &&
	       pipe <= REMAPPR_RADIO_PIPE_LAST;
}

/* OR-merge every keyboard pipe's state into out (§15, rule 8): its KBD_STATE
 * (modifiers + usages 0..0x77), then its KBD_EXT (usages 0x78..0xA7). */
static void kbd_merge(const struct remappr_hub *hub, uint8_t out[REMAPPR_HUB_KBD_LEN])
{
	memset(out, 0, REMAPPR_HUB_KBD_LEN);
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		const struct remappr_hub_pipe *pp = &hub->pipe[p];

		if (!pp->kbd_any) {
			continue;
		}
		for (size_t i = 0; i < REMAPPR_RADIO_KBD_PAYLOAD; i++) {
			out[i] |= pp->kbd[i];
		}
		for (size_t i = 0; i < REMAPPR_RADIO_KBD_EXT_PAYLOAD; i++) {
			out[REMAPPR_RADIO_KBD_PAYLOAD + i] |= pp->kbd_ext[i];
		}
	}
}

/* Re-merge and emit only when the merged report actually changed —
 * keepalives and repeats otherwise become duplicate USB reports. */
static int kbd_emit_if_changed(struct remappr_hub *hub,
			       struct remappr_hub_out *out)
{
	uint8_t merged[REMAPPR_HUB_KBD_LEN];

	kbd_merge(hub, merged);
	if (memcmp(merged, hub->kbd_last, sizeof(merged)) == 0) {
		return 0;
	}
	memcpy(hub->kbd_last, merged, sizeof(merged));
	memcpy(out->kbd, merged, sizeof(merged));
	return REMAPPR_HUB_ACT_KBD_REPORT;
}

/* OR of every pipe's held mouse buttons: two pointers (or a keyboard's mouse
 * keys and a mouse) share the one host pointer, so one releasing must not drop
 * a button the other still holds. */
static uint8_t mouse_buttons_merged(const struct remappr_hub *hub)
{
	uint8_t b = 0U;

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		b |= hub->pipe[p].mouse_buttons;
	}
	return b;
}

static void teardown_pipe_session(struct remappr_hub *hub, uint8_t pipe)
{
	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	if (pp->session_up) {
		remappr_session_reset(&pp->session);
		pp->session_up = false;
	}
	/* Release any §6.4 relay ownership: a real teardown (reset / §17 MIC-abuse
	 * link-drop / unbond) ends the host-via-dongle session. NOT reached on a
	 * normal failsafe/radio flap, so this never fights link supervision. */
	pp->ctrl_owner = REMAPPR_ORIGIN_NONE;
	pp->ctrl_owner_deadline_ms = 0U;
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
	remappr_failsafe_init(&hub->failsafe, cfg->failsafe_us,
			      cfg->roster_live_us);

	for (size_t i = 0; bonds != NULL && i < bond_count; i++) {
		const struct remappr_hub_bond *b = &bonds[i];

		if (!hub_pipe_valid(b->pipe) || hub->pipe[b->pipe].bonded) {
			return REMAPPR_RP_EINVAL;
		}

		struct remappr_hub_pipe *pp = &hub->pipe[b->pipe];

		pp->bonded = true;
		pp->device_type = b->device_type;
		pp->node_role = b->node_role; /* §5 master role, persisted at bond time */
		pp->short_id = b->short_id; /* RUCP §6 relay address (0 = unassigned) */
		memcpy(pp->ltk, b->ltk, REMAPPR_RADIO_LTK_LEN);
		memcpy(pp->device_id, b->device_id, REMAPPR_PAIR_DEVICE_ID_LEN);
		if (b->uid_known) {
			memcpy(hub->node_uid[b->pipe], b->uid, REMAPPR_NODE_UID_LEN);
			hub->uid_known |= (uint8_t)(1U << b->pipe);
		}
#if REMAPPR_HUB_NODE_MEMBERS > 0
		/* Asked once even with its UID stored: only its reply says whether
		 * it coordinates a cluster (and is asked every round after). */
		hub->coord_pipes |= (uint8_t)(1U << b->pipe);
#endif
	}

	/* §6.4: zero-init left every ctrl_owner == 0 == REMAPPR_ORIGIN_USB (a valid
	 * origin), which would falsely read as USB-owned. Seed the unclaimed sentinel.
	 * Likewise seed battery_soc to "unknown" (0xFF, not the zero-init 0 = 0%). */
	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST; p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		hub->pipe[p].ctrl_owner = REMAPPR_ORIGIN_NONE;
		hub->pipe[p].battery_soc = 0xFFU; /* unknown until a node reports */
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

	/* remappr_session_dgl_handle_req resets the old session itself — a
	 * resume replaces it outright (§17) — except for a retransmit of the
	 * REQ that made the live session, which gets the same RSP again. */
	int n = remappr_session_dgl_handle_req(&pp->session, pp->ltk, payload,
					       len, scratch, sizeof(scratch));

	if (n < 0) {
		return n;
	}
	pp->session_up = true;
	return hub_tx_pair(out, pipe, scratch, n);
}

static const uint8_t gamepad_neutral[REMAPPR_RADIO_GAMEPAD_PAYLOAD] =
	REMAPPR_RADIO_GAMEPAD_NEUTRAL;

/* Put the gamepad interface back to neutral: no buttons, hat centred, axes 0. */
static int gamepad_release(struct remappr_hub_out *out)
{
	memcpy(out->gamepad, gamepad_neutral, sizeof(out->gamepad));
	return REMAPPR_HUB_ACT_GAMEPAD;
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

	case REMAPPR_RADIO_REPORT_KBD_EXT:
		memcpy(pp->kbd_ext, payload, REMAPPR_RADIO_KBD_EXT_PAYLOAD);
		pp->kbd_any = true;
		return kbd_emit_if_changed(hub, out);

	case REMAPPR_RADIO_REPORT_MOUSE:
		if (remappr_radio_mouse_decode(payload, &out->mouse) !=
		    REMAPPR_RP_OK) {
			return REMAPPR_RP_EINVAL;
		}
		/* Buttons are state: keep each pipe's and send their union, so
		 * one pipe's release can't drop a button another still holds. */
		pp->mouse_buttons = out->mouse.buttons;
		out->mouse.buttons = mouse_buttons_merged(hub);
		hub->mouse_pipe = (pp->mouse_buttons != 0U) ? pipe : hub->mouse_pipe;
		if (hub->mouse_pipe == pipe && pp->mouse_buttons == 0U) {
			hub->mouse_pipe = 0U;
		}
		return REMAPPR_HUB_ACT_MOUSE_REPORT;

	case REMAPPR_RADIO_REPORT_CONSUMER: {
		const uint16_t usage = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);

		/* One usage at a time on the host: the latest press wins, and only
		 * the pipe holding it may release it. */
		if (usage == 0U && hub->consumer_pipe != 0U && hub->consumer_pipe != pipe) {
			return 0;
		}
		out->consumer = usage;
		hub->consumer_pipe = (usage != 0U) ? pipe : 0U;
		return REMAPPR_HUB_ACT_CONSUMER;
	}

	case REMAPPR_RADIO_REPORT_SYSTEM:
		if (payload[0] == 0U && hub->system_pipe != 0U && hub->system_pipe != pipe) {
			return 0; /* another pipe holds the usage: not ours to release */
		}
		out->system = payload[0];
		hub->system_pipe = (out->system != 0U) ? pipe : 0U;
		return REMAPPR_HUB_ACT_SYSTEM;

	case REMAPPR_RADIO_REPORT_GAMEPAD:
		/* Full state, forwarded verbatim. Like the mouse buttons, the pipe
		 * that last moved it off neutral owns putting it back. */
		memcpy(out->gamepad, payload, REMAPPR_RADIO_GAMEPAD_PAYLOAD);
		hub->gamepad_pipe = (memcmp(payload, gamepad_neutral,
					    sizeof(gamepad_neutral)) != 0)
					    ? pipe
					    : 0U;
		return REMAPPR_HUB_ACT_GAMEPAD;

	case REMAPPR_RADIO_REPORT_CHAN_FAIL:
		/* §16: the node's PTX exhausted retransmits on payload[0] (only it
		 * can observe an uplink loss). Record a fail sample — the chanmap
		 * swaps the channel out once its window crosses threshold, and the
		 * next beacon carries the new map to every node. No HID action. */
		(void)remappr_hub_channel_result(hub, payload[0], false);
		return 0;

	case REMAPPR_RADIO_REPORT_ROLE:
		/* §5 live role: a node-bus election/handover changed this node's
		 * election role — refresh the §5.9 roster so GET_MASTER/LIST_NODES
		 * track the live master without a re-pair. No HID action. */
		(void)remappr_hub_node_set_role(hub, pipe, payload[0]);
		return 0;

	case REMAPPR_RADIO_REPORT_BATTERY:
		/* §5.9 battery: only the node can read its own charge, so this is
		 * the directory's sole source — without it LIST_NODES /
		 * GET_NODE_INFO report 0 for every node forever. No HID action. */
		(void)remappr_hub_node_set_battery(
			hub, pipe, payload[0],
			(v->payload_len >= REMAPPR_RADIO_BATTERY_PAYLOAD) ? payload[1] : 0U);
		return 0;

#if defined(CONFIG_REMAPPR_PEER_LINK)
	case REMAPPR_RADIO_REPORT_POLL:
		out->poll_us = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
			       ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
		return REMAPPR_HUB_ACT_POLL;
#endif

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
		return hub_rx_pairing_pipe(hub, &data[v.payload_off],
				       v.payload_len, out);
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	if (!pp->bonded) {
		return REMAPPR_RP_EINVAL; /* traffic on an unbonded pipe */
	}

	/* Any frame from a bonded device is liveness — even one that fails to
	 * open (the radio got it; crypto state is a separate problem with its
	 * own §17 policy). The ACK-bitmap bit is not: it says the session took
	 * a frame lately, so a device whose frames reach the radio but not a
	 * session (we dropped it below) learns to resume (§17). */
	remappr_failsafe_rx(&hub->failsafe, pipe, now_us);

	if (v.report == REMAPPR_RADIO_REPORT_PAIR) {
		int n = rx_session_handshake(hub, pipe, &data[v.payload_off],
					     v.payload_len, out);

		if (n >= 0) {
			pp->ack_hold = REMAPPR_RADIO_ACK_HOLD_PERIODS;
		}
		return n;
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
		pp->ack_hold = REMAPPR_RADIO_ACK_HOLD_PERIODS;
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
	pp->ack_hold = REMAPPR_RADIO_ACK_HOLD_PERIODS;

	if (cls == REMAPPR_SESSION_CTRL) {
		memcpy(hub->ctrl_buf, &buf[v.payload_off], v.payload_len);
		out->ctrl = hub->ctrl_buf;
		out->ctrl_len = (uint8_t)v.payload_len;
		out->ctrl_pipe = pipe;
		return REMAPPR_HUB_ACT_CTRL_RX;
	}
#if defined(CONFIG_REMAPPR_RADIO_PEER_AGE)
	/* Every input report of a peer image ends with its u16 LE capture age;
	 * parse checked the length, and other reports carry none. */
	if (remappr_radio_peer_aged(v.report)) {
		const uint8_t *age = &buf[v.mic_off - REMAPPR_RADIO_PEER_AGE_LEN];

		out->age_us = (uint16_t)(age[0] | ((uint16_t)age[1] << 8));
	}
#endif
	return route_input(hub, pipe, &v, &buf[v.payload_off], out);
}

int remappr_hub_tick(struct remappr_hub *hub, uint32_t now_us,
		     struct remappr_hub_out *out)
{
	if (hub == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));

	/* Releases an unbond left owed (its pipe's failsafe was cleared with the
	 * bond, so nothing else would ever lift a key/usage it was holding). The
	 * keyboard bit just forces a re-merge below; the unbond already zeroed the
	 * pipe's contribution. */
	uint16_t owed = hub->release_pending;
	int actions = 0;

	hub->release_pending = 0U;
	if ((owed & REMAPPR_HUB_ACT_CONSUMER) != 0U) {
		out->consumer = 0U;
		actions |= REMAPPR_HUB_ACT_CONSUMER;
	}
	if ((owed & REMAPPR_HUB_ACT_SYSTEM) != 0U) {
		out->system = 0U;
		actions |= REMAPPR_HUB_ACT_SYSTEM;
	}
	if ((owed & REMAPPR_HUB_ACT_MOUSE_REPORT) != 0U) {
		out->mouse = (struct remappr_radio_mouse){0};
		out->mouse.buttons = mouse_buttons_merged(hub); /* other pipes' held */
		actions |= REMAPPR_HUB_ACT_MOUSE_REPORT;
	}
	if ((owed & REMAPPR_HUB_ACT_GAMEPAD) != 0U) {
		actions |= gamepad_release(out);
	}

	uint8_t expired = remappr_failsafe_tick(&hub->failsafe, now_us);

	if (expired == 0U) {
		if ((owed & REMAPPR_HUB_ACT_KBD_REPORT) != 0U) {
			actions |= kbd_emit_if_changed(hub, out);
		}
		return actions;
	}

	for (uint8_t p = REMAPPR_RADIO_PIPE_FIRST;
	     p <= REMAPPR_RADIO_PIPE_LAST; p++) {
		if ((expired & (1U << p)) == 0U) {
			continue;
		}

		struct remappr_hub_pipe *pp = &hub->pipe[p];

		/* All-keys-up for the dead link (§15): drop its keyboard
		 * contribution, release a held consumer/system usage and mouse
		 * buttons, and put a gamepad it held off neutral back. */
		memset(pp->kbd, 0, sizeof(pp->kbd));
		memset(pp->kbd_ext, 0, sizeof(pp->kbd_ext));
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
		if (pp->mouse_buttons != 0U) {
			pp->mouse_buttons = 0U;
			if (hub->mouse_pipe == p) {
				hub->mouse_pipe = 0U;
			}
			out->mouse = (struct remappr_radio_mouse){0};
			out->mouse.buttons = mouse_buttons_merged(hub); /* the others' */
			actions |= REMAPPR_HUB_ACT_MOUSE_REPORT;
		}
		if (hub->gamepad_pipe == p) {
			hub->gamepad_pipe = 0U;
			actions |= gamepad_release(out);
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
		if (hub->pipe[p].ack_hold > 0U) {
			b.ack_bitmap |= (uint8_t)(1U << p);
			hub->pipe[p].ack_hold--;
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

#define CHANMAP_BLOB_VERSION 1U

int remappr_hub_chanmap_save(const struct remappr_hub *hub, uint8_t *out, size_t cap)
{
	if (hub == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	const struct remappr_chanmap *m = &hub->chanmap;
	const size_t need = 4U + (size_t)m->count + m->pool_count;

	if (cap < need) {
		return REMAPPR_RP_ENOSPC;
	}
	out[0] = CHANMAP_BLOB_VERSION;
	out[1] = m->map_gen;
	out[2] = m->count;
	out[3] = m->pool_count;
	memcpy(&out[4], m->map, m->count);
	memcpy(&out[4 + m->count], m->pool, m->pool_count);
	return (int)need;
}

int remappr_hub_chanmap_load(struct remappr_hub *hub, const uint8_t *in, size_t len)
{
	if (hub == NULL || in == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (len < 4U || in[0] != CHANMAP_BLOB_VERSION ||
	    len != 4U + (size_t)in[2] + in[3]) {
		return REMAPPR_RP_EINVAL;
	}
	return remappr_chanmap_restore(&hub->chanmap, &in[4], in[2], in[1],
				       &in[4 + in[2]], in[3]);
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
			hub->pair_free_pipe = p;
			return p;
		}
	}
	return REMAPPR_RP_EINVAL; /* all 7 bonds taken (§15 documented limit) */
}

int remappr_hub_unbond(struct remappr_hub *hub, uint8_t pipe)
{
	if (hub == NULL || !hub_pipe_valid(pipe) || !hub->pipe[pipe].bonded) {
		return REMAPPR_RP_EINVAL;
	}

	struct remappr_hub_pipe *pp = &hub->pipe[pipe];

	/* The failsafe that would release whatever this pipe still holds is cleared
	 * with the bond, so owe the release to the next remappr_hub_tick instead of
	 * leaving a key / media usage stuck on the host. */
	if (pp->kbd_any) {
		hub->release_pending |= REMAPPR_HUB_ACT_KBD_REPORT;
	}
	if (hub->consumer_pipe == pipe) {
		hub->consumer_pipe = 0U;
		hub->release_pending |= REMAPPR_HUB_ACT_CONSUMER;
	}
	if (hub->system_pipe == pipe) {
		hub->system_pipe = 0U;
		hub->release_pending |= REMAPPR_HUB_ACT_SYSTEM;
	}
	if (pp->mouse_buttons != 0U || hub->mouse_pipe == pipe) {
		if (hub->mouse_pipe == pipe) {
			hub->mouse_pipe = 0U;
		}
		hub->release_pending |= REMAPPR_HUB_ACT_MOUSE_REPORT;
	}
	if (hub->gamepad_pipe == pipe) {
		hub->gamepad_pipe = 0U;
		hub->release_pending |= REMAPPR_HUB_ACT_GAMEPAD;
	}

	teardown_pipe_session(hub, pipe);
	remappr_failsafe_clear(&hub->failsafe, pipe);
	/* Zeroizing wipe: the pipe carries the LTK. */
	remappr_crypto_zeroize(pp, sizeof(*pp));
	__atomic_and_fetch(&hub->uid_known, (uint8_t)~(1U << pipe), __ATOMIC_RELEASE);
#if REMAPPR_HUB_NODE_MEMBERS > 0
	__atomic_store_n(&hub->node_member_n[pipe], 0U, __ATOMIC_RELEASE);
	hub->coord_pipes &= (uint8_t)~(1U << pipe);
#endif
	pp->ctrl_owner = REMAPPR_ORIGIN_NONE; /* the wipe left it 0 == USB; §6.4 */
	return REMAPPR_RP_OK;
}
