/*
 * Remappr radio link — transmit + input scheduling, TDMA service loop (split out of link.c for navigability; see
 * link_internal.h). Pure logic over radio_proto + radio_crypto; all state is
 * in the caller-owned struct remappr_link. Cross-TU helpers use the rl_ prefix.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_link.h>
/* Header-only (stdint/stdbool): for REMAPPR_BATTERY_SOC_UNKNOWN, the one
 * out-of-range charge value the §5.9 battery report is allowed to carry. */
#include <remappr/battery.h>

#include "link_internal.h"

#include <string.h>

/* Seal a §6 reply fragment into @p dst as a CTRL radio frame, returning the
 * sealed length or a negative error. The 0xE2 reply rides verbatim as the CTRL
 * payload — no extra header (§6.2). The session counter advances per seal, so
 * fragments MUST be sealed in the order they will be transmitted; send_ctrl is
 * called in FRAG order and the ctrl_q preserves it. */
static int ctrl_seal_frame(struct remappr_link *link, uint8_t *dst, size_t dcap,
			   const uint8_t *frame, size_t len)
{
	struct remappr_radio_view v;
	int blen = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 0, frame, len,
				       dst, dcap, &v);

	if (blen < 0) {
		return blen;
	}

	int err = remappr_session_seal(&link->session, REMAPPR_SESSION_CTRL, dst,
				       (size_t)blen, &v);

	if (err != REMAPPR_RC_OK) {
		return err;
	}
	return blen;
}

/* Promote the next queued FRAG-tail frame into the in-flight ctrl_pend head once
 * the prior head retires (ACK / give-up). No-op on an empty tail; the bytes are
 * already sealed, so this only re-homes them and resets the head's TX state. */
static void ctrl_promote_next(struct remappr_link *link)
{
	if (link->ctrl_q_count == 0U) {
		return;
	}

	const struct remappr_link_ctrl_qframe *q = &link->ctrl_q[link->ctrl_q_head];

	memcpy(link->ctrl_pend, q->frame, q->len);
	link->ctrl_pend_len = q->len;
	link->ctrl_pend_pipe = link->bond.link.pipe;
	link->ctrl_pend_sent = false;
	link->ctrl_pend_sent_us = 0;
	link->ctrl_pend_retries = 0;
	link->ctrl_q_head = (uint8_t)((link->ctrl_q_head + 1U) %
				      REMAPPR_LINK_CTRL_FIFO_DEPTH);
	link->ctrl_q_count--;
}

static int ctrl_stage(struct remappr_link *link, const uint8_t *frame,
		      size_t len)
{
	if (link->state != REMAPPR_LINK_LINKED || !link->session.established) {
		return REMAPPR_RP_EINVAL; /* nothing to seal toward */
	}
	if (len == 0U || len > REMAPPR_RADIO_CTRL_MAX) {
		return REMAPPR_RP_ETOOLONG; /* §6.2 CTRL payload cap */
	}

	/* Head free: seal this fragment straight into ctrl_pend (a single-frame
	 * reply, or the FIRST frame of a §9.2 chain). Otherwise a chain is already
	 * draining — append behind the head into the ctrl_q ring, promoted as each
	 * in-flight frame ACKs (remappr_link_tx_acked). The whole chain is sent in
	 * ONE host round-trip: GET_KEY_LAYOUT no longer costs N request legs. */
	if (link->ctrl_pend_len == 0U) {
		int blen = ctrl_seal_frame(link, link->ctrl_pend,
					   sizeof(link->ctrl_pend), frame, len);

		if (blen < 0) {
			return blen;
		}
		link->ctrl_pend_len = (uint8_t)blen;
		link->ctrl_pend_pipe = link->bond.link.pipe;
		link->ctrl_pend_sent = false;
		link->ctrl_pend_sent_us = 0;
		link->ctrl_pend_retries = 0;
	} else {
		if (link->ctrl_q_count >= REMAPPR_LINK_CTRL_FIFO_DEPTH) {
			return REMAPPR_RP_ENOSPC; /* chain deeper than the ring */
		}

		uint8_t tail = (uint8_t)((link->ctrl_q_head + link->ctrl_q_count) %
					 REMAPPR_LINK_CTRL_FIFO_DEPTH);
		int blen = ctrl_seal_frame(link, link->ctrl_q[tail].frame,
					   sizeof(link->ctrl_q[tail].frame),
					   frame, len);

		if (blen < 0) {
			return blen;
		}
		link->ctrl_q[tail].len = (uint8_t)blen;
		link->ctrl_q_count++;
	}
	return REMAPPR_RP_OK;
}

/* Re-arm the in-flight §6 reply for the next owner slot, or give up once the
 * retry budget is spent. Giving up drops the ctrl_q tail too: a lost fragment
 * breaks the whole reply, and orphaned FRAG_MORE frames are useless to the
 * host, whose relay round-trip times out and re-issues the read. Either way
 * input is no longer held behind a reply that is not on the air. */
static void ctrl_retry(struct remappr_link *link)
{
	/* Fast failures (each send reported lost, re-sent next owner slot) burn
	 * the count in a few ms, inside one burst of interference on one channel
	 * (HW: runs of 7 at 1 ms). So the budget also spans two channel dwells:
	 * the retries reach the next channel before the reply is given up. */
	const uint32_t floor_us = 2U * REMAPPR_RADIO_HOP_PERIODS * rl_period_of(link);

	if (link->ctrl_pend_retries == 0U) {
		link->ctrl_pend_first_us = link->ctrl_pend_sent_us;
	}
	if (link->ctrl_pend_retries < REMAPPR_LINK_CTRL_RETRY_MAX ||
	    (uint32_t)(link->ctrl_pend_sent_us - link->ctrl_pend_first_us) < floor_us) {
		if (link->ctrl_pend_retries < UINT8_MAX) {
			link->ctrl_pend_retries++;
		}
		link->ctrl_pend_sent = false; /* re-send next owner slot */
		link->stat_relay[REMAPPR_RELAY_TX_RETRY]++;
		return;
	}
	link->stat_relay[REMAPPR_RELAY_TX_GAVE_UP]++;
	rl_ctrl_clear(link);
}

int remappr_link_send_ctrl(struct remappr_link *link, const uint8_t *frame,
			   size_t len, uint32_t now_us,
			   struct remappr_link_out *out)
{
	if (link == NULL || frame == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	/* Send time is stamped at TX in remappr_link_service. */
	int err = ctrl_stage(link, frame, len);

	if (err < 0) {
		link->stat_relay[REMAPPR_RELAY_TX_STAGE_FAIL]++;
		return err;
	}
	link->stat_relay[REMAPPR_RELAY_TX_STAGED]++;
	/* Extend the control-grace window across the reply's TX/retry lifetime too, so
	 * a supervision trip is held off from request-RX right through to the ACK. */
	link->last_ctrl_us = now_us;
	return REMAPPR_RP_OK;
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
	link->wake_probe = 0U; /* heard: the prediction (or a probe) was right */
	/* Evidence for the session check on the next beacon (link_rx.c). */
	if (link->state == REMAPPR_LINK_LINKED) {
		link->uplink_acked_epoch = rl_epoch_at(link, now_us);
		link->uplink_acked = true;
	}
	/* The uplink just ACKed carried the keyboard state on the air: it reached
	 * the dongle, so a queued successor may follow in the next owner slot. */
	if (link->kbd_in_flight) {
		link->kbd_in_flight = false;
		link->kbd_acked = true;
	}
	/* Likewise a mouse frame: delivered, its kept copy is done with. */
	link->mouse_in_flight = false;
	/* A gamepad frame with the newest state: delivered, nothing more owed. */
	if (link->gamepad_in_flight) {
		link->gamepad_in_flight = false;
		link->gamepad_unacked = false;
	}
	if (link->kbd_ext_in_flight) {
		link->kbd_ext_in_flight = false;
		link->kbd_ext_unacked = false;
	}
	/* Input is gated while a §6 relay reply is in flight, so a HW-ACKed uplink
	 * here is the in-flight fragment reaching the dongle: retire it and promote
	 * the next FRAG-tail frame (if any) into the head, so the chain streams one
	 * frame per owner slot. An empty tail leaves the head cleared and un-gates
	 * input, so the ACK of the LAST fragment ends the burst. */
	link->ctrl_in_flight = false;
	if (link->ctrl_pend_len > 0U && link->ctrl_pend_sent) {
		link->stat_relay[REMAPPR_RELAY_TX_ACKED]++;
		link->ctrl_pend_len = 0U;
		link->ctrl_pend_retries = 0U;
		ctrl_promote_next(link);
		if (link->polling) {
			rl_poll_open(link, now_us); /* linger from the last reply frame */
		}
	}
}

void remappr_link_note_tx_fail(struct remappr_link *link, uint8_t channel)
{
	if (link == NULL) {
		return;
	}
	/* An unACKed mouse frame owes a re-send while the session that sealed it
	 * lives (see mouse_frame in radio_link.h). */
	if (link->mouse_in_flight && link->state == REMAPPR_LINK_LINKED) {
		link->mouse_resend = link->mouse_retries < REMAPPR_LINK_MOUSE_RETRY_MAX;
	}
	link->mouse_in_flight = false;
	/* A keyboard state the radio reports lost owes another send, however many
	 * of its k sends are used: the state queued behind it (a tap's release)
	 * only takes over once this one is delivered. Taking over after k sends,
	 * ACKed or not, lost the press of a tap on a lossy link. */
	if (link->kbd_in_flight && link->state == REMAPPR_LINK_LINKED &&
	    link->kbd_tx.pending == 0U) {
		link->kbd_tx.pending = 1U;
	}
	link->kbd_in_flight = false;
	/* An unACKed gamepad state stays owed: the next slot sends the newest. */
	link->gamepad_in_flight = false;
	link->kbd_ext_in_flight = false;
	/* A relay reply whose TX the radio reports failed is re-sent in the next
	 * owner slot, not after the RETRY_PERIODS timeout: input waits behind it,
	 * so idling there left the node silent past the dongle failsafe — the host
	 * saw a held key released mid-hold, and a tap in that window was lost. */
	if (link->ctrl_in_flight) {
		link->ctrl_in_flight = false;
		ctrl_retry(link);
	}
	/* Just woken and not heard: our dwell guess may be one off — try the
	 * neighbours; that miss says nothing about the channel's quality. */
	if (link->wake_probe != 0U) {
		rl_wake_probe_step(link);
		return;
	}
	/* Only a healthy bonded link yields a meaningful channel verdict; an
	 * off-link miss is the ordinary own-TX deaf window, not RF loss. channel 0
	 * doubles as the "nothing pending" sentinel (the hop-map seeds never use
	 * it). Keep the MOST RECENT failed channel: reports drain within a period,
	 * so at 25 Hz at most one fail accrues between drains — a rare overwrite
	 * just defers one channel's report, which recurs if it keeps failing. */
	if (link->state != REMAPPR_LINK_LINKED || !link->synced || channel == 0U) {
		return;
	}
	link->stat_tx_chan_fail++; /* §20 observability counter */
	link->chan_fail_pending = channel;
}

void remappr_link_set_role(struct remappr_link *link, uint8_t role)
{
	if (link == NULL || role == 0U) {
		return; /* IDLE carries no MAIN/FOLLOWER bit — nothing to say */
	}
	if (link->cfg.node_role == role && link->role_pending == 0U) {
		return; /* idempotent: already reported (or seeded at pair) */
	}
	/* Future re-pairs seed the new value (PAIR_REQ v3); the live session
	 * gets a REPORT_ROLE uplink at the next free owner slot. Armed even
	 * before LINKED — it drains once the session is up. */
	link->cfg.node_role = role;
	link->role_pending = role;
}

void remappr_link_set_battery(struct remappr_link *link, uint8_t soc_percent,
			      uint8_t flags)
{
	if (link == NULL) {
		return;
	}
	if (soc_percent > 100U && soc_percent != REMAPPR_BATTERY_SOC_UNKNOWN) {
		return; /* a bad sensor read never reaches the wire */
	}
	if (link->battery_pending && link->battery_soc == soc_percent &&
	    link->battery_flags == flags) {
		return; /* this exact value is already queued — do not re-arm */
	}
	link->battery_soc = soc_percent;
	link->battery_flags = flags;
	link->battery_pending = true;
}

/* ---- input ------------------------------------------------------------------------ */

/* Ring index of the newest queued keyboard state (kbd_q_count > 0). */
static uint8_t rl_kbd_tail(const struct remappr_link *link)
{
	return (uint8_t)((link->kbd_q_head + link->kbd_q_count - 1U) %
			 REMAPPR_LINK_KBD_QUEUE_DEPTH);
}

/* Put @p nkro on the air: it owes its k sends and no ACK has seen it yet. */
static void rl_kbd_set_current(struct remappr_link *link, const uint8_t *nkro)
{
	memcpy(link->kbd, nkro, REMAPPR_RADIO_KBD_PAYLOAD);
	link->kbd_acked = false;
	remappr_kbd_tx_change(&link->kbd_tx);
}

void rl_kbd_collapse(struct remappr_link *link)
{
	if (link->kbd_q_count == 0U) {
		return;
	}
	rl_kbd_set_current(link, link->kbd_q[rl_kbd_tail(link)]);
	link->kbd_q_head = 0U;
	link->kbd_q_count = 0U;
}

/* Once the state on the air is delivered (ACKed) or has used its k sends, the
 * next queued one takes its place. A send the radio reports lost re-arms one
 * more (remappr_link_note_tx_fail), so a state is only passed over unACKed when
 * no verdict came back at all. */
static void rl_kbd_advance(struct remappr_link *link)
{
	if (link->kbd_q_count == 0U ||
	    (!link->kbd_acked && link->kbd_tx.pending > 0U)) {
		return;
	}
	rl_kbd_set_current(link, link->kbd_q[link->kbd_q_head]);
	link->kbd_q_head = (uint8_t)((link->kbd_q_head + 1U) % REMAPPR_LINK_KBD_QUEUE_DEPTH);
	link->kbd_q_count--;
}

int remappr_link_input_kbd(struct remappr_link *link,
			   const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD])
{
	if (link == NULL || nkro == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	const uint8_t *newest = (link->kbd_q_count > 0U) ? link->kbd_q[rl_kbd_tail(link)]
							 : link->kbd;

	if (memcmp(newest, nkro, REMAPPR_RADIO_KBD_PAYLOAD) == 0) {
		return REMAPPR_RP_OK;
	}
	/* Replace the state on the air only when nothing is queued and it no
	 * longer owes a delivery (or nothing is sent at all, off the link). Else
	 * queue behind it: overwriting a state that never left — the press of an
	 * instant tap — loses the key. */
	bool owed = !link->kbd_acked && link->kbd_tx.pending > 0U;

	if (link->kbd_q_count == 0U && (!owed || link->state != REMAPPR_LINK_LINKED)) {
		rl_kbd_set_current(link, nkro);
		return REMAPPR_RP_OK;
	}
	if (link->kbd_q_count == REMAPPR_LINK_KBD_QUEUE_DEPTH) {
		/* Full: fold into the newest entry; everything before it survives. */
		memcpy(link->kbd_q[rl_kbd_tail(link)], nkro, REMAPPR_RADIO_KBD_PAYLOAD);
		return REMAPPR_RP_OK;
	}
	link->kbd_q_count++;
	memcpy(link->kbd_q[rl_kbd_tail(link)], nkro, REMAPPR_RADIO_KBD_PAYLOAD);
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
	/* Presses not yet sent that this report releases: keep them in the
	 * pending frame (a click shorter than the send interval would vanish) and
	 * owe the release to the frame after it. */
	const uint8_t unsent_press = (uint8_t)(acc->buttons & ~link->mouse_sent_buttons);
	const uint8_t lost = (uint8_t)(unsent_press & ~m->buttons);

	if (link->mouse_pending && lost != 0U) {
		acc->buttons = (uint8_t)(m->buttons | lost);
		link->mouse_next_buttons = m->buttons;
		link->mouse_next_owed = true;
	} else if (link->mouse_next_owed) {
		link->mouse_next_buttons = m->buttons; /* newest state follows */
	} else {
		acc->buttons = m->buttons;
	}
	acc->dx = sat16((int32_t)acc->dx + m->dx);
	acc->dy = sat16((int32_t)acc->dy + m->dy);
	acc->wheel = sat8((int32_t)acc->wheel + m->wheel);
	acc->hwheel = sat8((int32_t)acc->hwheel + m->hwheel);
	link->mouse_pending = true;
	return REMAPPR_RP_OK;
}

static const uint8_t gamepad_neutral[REMAPPR_RADIO_GAMEPAD_PAYLOAD] =
	REMAPPR_RADIO_GAMEPAD_NEUTRAL;

void rl_gamepad_reset(struct remappr_link *link)
{
	memcpy(link->gamepad, gamepad_neutral, sizeof(link->gamepad));
	link->gamepad_unacked = false;
	link->gamepad_in_flight = false;
}

void rl_gamepad_link_lost(struct remappr_link *link)
{
	link->gamepad_in_flight = false;
	link->gamepad_unacked =
		memcmp(link->gamepad, gamepad_neutral, sizeof(link->gamepad)) != 0;
}

int remappr_link_input_gamepad(struct remappr_link *link,
			       const uint8_t report[REMAPPR_RADIO_GAMEPAD_PAYLOAD])
{
	if (link == NULL || report == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (memcmp(link->gamepad, report, sizeof(link->gamepad)) == 0) {
		return REMAPPR_RP_OK; /* the newest state already: nothing new */
	}
	memcpy(link->gamepad, report, sizeof(link->gamepad));
	link->gamepad_unacked = true;
	/* A frame on the air now carries a stale state: its ACK retires nothing. */
	link->gamepad_in_flight = false;
	return REMAPPR_RP_OK;
}

/* Ring index of the newest queued KBD_EXT state (kbd_ext_q_count > 0). */
static uint8_t rl_kbd_ext_tail(const struct remappr_link *link)
{
	return (uint8_t)((link->kbd_ext_q_head + link->kbd_ext_q_count - 1U) %
			 REMAPPR_LINK_KBD_QUEUE_DEPTH);
}

/* Put @p ext on the air: owed until an ACKed frame carries it. */
static void rl_kbd_ext_set_current(struct remappr_link *link, const uint8_t *ext)
{
	memcpy(link->kbd_ext, ext, REMAPPR_RADIO_KBD_EXT_PAYLOAD);
	link->kbd_ext_unacked = true;
	link->kbd_ext_in_flight = false; /* a frame on the air is stale now */
}

void rl_kbd_ext_link_lost(struct remappr_link *link)
{
	static const uint8_t none[REMAPPR_RADIO_KBD_EXT_PAYLOAD];

	/* The dongle's failsafe released every key with the link, so the states
	 * between are moot: only the newest one matters. */
	if (link->kbd_ext_q_count > 0U) {
		memcpy(link->kbd_ext, link->kbd_ext_q[rl_kbd_ext_tail(link)],
		       sizeof(link->kbd_ext));
		link->kbd_ext_q_head = 0U;
		link->kbd_ext_q_count = 0U;
	}
	link->kbd_ext_in_flight = false;
	/* Re-send only a state that still holds a key. */
	link->kbd_ext_unacked = memcmp(link->kbd_ext, none, sizeof(none)) != 0;
}

/* Once the state on the air is delivered, the next queued one takes its place. */
static void rl_kbd_ext_advance(struct remappr_link *link)
{
	if (link->kbd_ext_q_count == 0U || link->kbd_ext_unacked) {
		return;
	}
	rl_kbd_ext_set_current(link, link->kbd_ext_q[link->kbd_ext_q_head]);
	link->kbd_ext_q_head = (uint8_t)((link->kbd_ext_q_head + 1U) %
					 REMAPPR_LINK_KBD_QUEUE_DEPTH);
	link->kbd_ext_q_count--;
}

int remappr_link_input_kbd_ext(struct remappr_link *link,
			       const uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD])
{
	if (link == NULL || ext == NULL) {
		return REMAPPR_RP_EINVAL;
	}

	const uint8_t *newest = (link->kbd_ext_q_count > 0U)
					? link->kbd_ext_q[rl_kbd_ext_tail(link)]
					: link->kbd_ext;

	if (memcmp(newest, ext, REMAPPR_RADIO_KBD_EXT_PAYLOAD) == 0) {
		return REMAPPR_RP_OK;
	}
	/* Replace the state on the air only when it was delivered (or nothing is
	 * sent at all, off the link). Else queue behind it: overwriting a state
	 * that never left — the press of an instant tap — loses the key. */
	if (link->kbd_ext_q_count == 0U &&
	    (!link->kbd_ext_unacked || link->state != REMAPPR_LINK_LINKED)) {
		rl_kbd_ext_set_current(link, ext);
		return REMAPPR_RP_OK;
	}
	if (link->kbd_ext_q_count == REMAPPR_LINK_KBD_QUEUE_DEPTH) {
		/* Full: fold into the newest entry; everything before it survives. */
		memcpy(link->kbd_ext_q[rl_kbd_ext_tail(link)], ext, REMAPPR_RADIO_KBD_EXT_PAYLOAD);
		return REMAPPR_RP_OK;
	}
	link->kbd_ext_q_count++;
	memcpy(link->kbd_ext_q[rl_kbd_ext_tail(link)], ext, REMAPPR_RADIO_KBD_EXT_PAYLOAD);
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
	return remappr_kbd_tx_due(&link->kbd_tx, now_us) || link->kbd_q_count > 0U ||
	       link->consumer_reps > 0U || link->system_reps > 0U ||
	       link->mouse_pending || link->mouse_resend || link->gamepad_unacked ||
	       link->kbd_ext_unacked || link->kbd_ext_q_count > 0U;
}

/* Input that changed and is owed a send, as opposed to a keepalive or a poll:
 * input_due without the timer. */
static bool input_change_due(const struct remappr_link *link)
{
	return link->kbd_tx.pending > 0U || link->kbd_q_count > 0U ||
	       link->consumer_reps > 0U || link->system_reps > 0U ||
	       link->mouse_pending || link->mouse_resend || link->gamepad_unacked ||
	       link->kbd_ext_unacked || link->kbd_ext_q_count > 0U;
}

/* A §6 reply that already failed and waits for its retry gives every other
 * owner slot to a changed input state. Its retries may run for two channel
 * dwells (ctrl_retry), and input held behind it that long tripped the dongle's
 * failsafe (HW: keys released mid-hold, then re-pressed when the queued states
 * arrived). Nothing is on the air at that point, so the ACK of the input frame
 * cannot be taken for the reply's (remappr_link_tx_acked checks ctrl_pend_sent).
 * A first send, keepalives and polls never take the reply's slot. */
static bool reply_yields(const struct remappr_link *link)
{
	return link->ctrl_pend_len > 0U && !link->ctrl_pend_sent &&
	       link->ctrl_pend_retries > 0U && !link->ctrl_yielded &&
	       input_change_due(link);
}

/* Put the kept mouse frame on the air again, unchanged: same counter, so the
 * dongle drops it if the first copy did arrive. */
static int tx_mouse_resend(struct remappr_link *link, uint32_t now_us,
			   struct remappr_link_out *out)
{
	memcpy(out->tx, link->mouse_frame, link->mouse_frame_len);
	out->tx_len = link->mouse_frame_len;
	out->tx_pipe = link->bond.link.pipe;
	out->tx_channel = rl_window_channel(link, rl_epoch_at(link, now_us));
	link->mouse_resend = false;
	link->mouse_retries++;
	link->mouse_in_flight = true;
	return REMAPPR_LINK_ACT_TX;
}

/* Keep a just-sealed mouse frame until its ACK verdict. */
static void mouse_keep(struct remappr_link *link, const uint8_t *frame,
		       uint8_t len)
{
	if (len > sizeof(link->mouse_frame)) {
		return; /* cannot happen (fixed size); then just no re-send */
	}
	memcpy(link->mouse_frame, frame, len);
	link->mouse_frame_len = len;
	link->mouse_retries = 0U;
	link->mouse_in_flight = true;
}

static bool any_nonzero(const uint8_t *p, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (p[i] != 0U) {
			return true;
		}
	}
	return false;
}

/* Is any input down right now? Held input gets the shorter keepalive
 * (REMAPPR_RADIO_KEEPALIVE_HELD_US_MAX) so the dongle failsafe cannot release
 * it over a couple of lost frames. */
static void rl_refresh_held(struct remappr_link *link)
{
	static const uint8_t gamepad_rest[REMAPPR_RADIO_GAMEPAD_PAYLOAD] =
		REMAPPR_RADIO_GAMEPAD_NEUTRAL;
	const bool held =
		any_nonzero(link->kbd, sizeof(link->kbd)) ||
		any_nonzero(link->kbd_ext, sizeof(link->kbd_ext)) ||
		link->consumer != 0U || link->system != 0U ||
		(link->mouse_sent_buttons | link->mouse_acc.buttons) != 0U ||
		memcmp(link->gamepad, gamepad_rest, sizeof(gamepad_rest)) != 0;

	remappr_kbd_tx_set_held(&link->kbd_tx, held);
}

static int tx_input_frame(struct remappr_link *link, uint32_t now_us,
			  struct remappr_link_out *out);

/* Emit one input frame, refreshing the held state on both sides of it (a
 * frame can carry a press or a release). */
static int tx_input(struct remappr_link *link, uint32_t now_us,
		    struct remappr_link_out *out)
{
	rl_refresh_held(link);

	int ret = tx_input_frame(link, now_us, out);

	rl_refresh_held(link);
	return ret;
}

/* Build + seal + emit one input frame (priority: kbd > kbd_ext > consumer >
 * system > gamepad > mouse) and advance its repeat bookkeeping. */
static int tx_input_frame(struct remappr_link *link, uint32_t now_us,
			  struct remappr_link_out *out)
{
	uint8_t payload[REMAPPR_RADIO_KBD_PAYLOAD];
	struct remappr_radio_view v;
	uint8_t report;
	const uint8_t *p;
	size_t plen;

	/* An owed mouse re-send goes before anything new is sealed. */
	if (link->mouse_resend) {
		return tx_mouse_resend(link, now_us, out);
	}
	rl_kbd_advance(link);
	rl_kbd_ext_advance(link);
	if (remappr_kbd_tx_due(&link->kbd_tx, now_us)) {
		report = REMAPPR_RADIO_REPORT_KBD_STATE;
		p = link->kbd;
		plen = REMAPPR_RADIO_KBD_PAYLOAD;
	} else if (link->kbd_ext_unacked) {
		report = REMAPPR_RADIO_REPORT_KBD_EXT;
		p = link->kbd_ext;
		plen = REMAPPR_RADIO_KBD_EXT_PAYLOAD;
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
	} else if (link->gamepad_unacked) {
		report = REMAPPR_RADIO_REPORT_GAMEPAD;
		p = link->gamepad;
		plen = REMAPPR_RADIO_GAMEPAD_PAYLOAD;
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
		link->kbd_in_flight = true;
		break;
	case REMAPPR_RADIO_REPORT_CONSUMER:
		link->consumer_reps--;
		break;
	case REMAPPR_RADIO_REPORT_SYSTEM:
		link->system_reps--;
		break;
	case REMAPPR_RADIO_REPORT_GAMEPAD:
		/* Stays owed until the ACK verdict for this frame retires it. */
		link->gamepad_in_flight = true;
		break;
	case REMAPPR_RADIO_REPORT_KBD_EXT:
		link->kbd_ext_in_flight = true;
		break;
	default: /* mouse: deltas move into the kept frame */
		link->mouse_sent_buttons = link->mouse_acc.buttons;
		memset(&link->mouse_acc, 0, sizeof(link->mouse_acc));
		link->mouse_pending = false;
		if (link->mouse_next_owed) {
			/* The release a short click owed: the next frame carries it. */
			link->mouse_acc.buttons = link->mouse_next_buttons;
			link->mouse_next_owed = false;
			link->mouse_pending = true;
		}
		break;
	}

	out->tx_len = (uint8_t)len;
	out->tx_pipe = link->bond.link.pipe;
	out->tx_channel = rl_window_channel(link, rl_epoch_at(link, now_us));
	if (report == REMAPPR_RADIO_REPORT_MOUSE) {
		mouse_keep(link, out->tx, out->tx_len);
	}
	return REMAPPR_LINK_ACT_TX;
}

/* One-byte input-class report (CHAN_FAIL / ROLE): same build/seal/address
 * dance as tx_input, one byte of payload, 4 B MIC on the live session. */
static int tx_report(struct remappr_link *link, uint32_t now_us,
		     struct remappr_link_out *out, uint8_t report,
		     const uint8_t *payload, size_t payload_len)
{
	struct remappr_radio_view v;
	int len = remappr_radio_build(report, 0, payload,
				      payload_len, out->tx,
				      sizeof(out->tx), &v);

	if (len < 0) {
		return len;
	}

	int err = remappr_session_seal(&link->session, REMAPPR_SESSION_INPUT,
				       out->tx, (size_t)len, &v);

	if (err != REMAPPR_RC_OK) {
		return err;
	}

	out->tx_len = (uint8_t)len;
	out->tx_pipe = link->bond.link.pipe;
	out->tx_channel = rl_window_channel(link, rl_epoch_at(link, now_us));
	return REMAPPR_LINK_ACT_TX;
}

static int tx_byte_report(struct remappr_link *link, uint32_t now_us,
			  struct remappr_link_out *out, uint8_t report,
			  uint8_t payload_byte)
{
	return tx_report(link, now_us, out, report, &payload_byte, 1U);
}

/* The §15 scan policy while unsynced: dwell on each candidate channel for
 * REMAPPR_LINK_SCAN_DWELL_PERIODS beacon periods (one full §16 hop cycle plus
 * margin), in rl_scan_next() order: the remembered map, every channel heard
 * from this dongle, the seed, then the rest of the band. */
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

	uint8_t channel = rl_scan_next(link);

	link->scan_active = true;
	link->scan_until_us = now_us + REMAPPR_LINK_SCAN_DWELL_PERIODS *
					       rl_period_of(link);
	return rl_emit_listen(link, out, channel);
}

/* Time from @p epoch_now to the next beacon. The dongle beacons once per dwell
 * (REMAPPR_RADIO_HOP_PERIODS periods), at the instants the last one anchors. */
static uint32_t us_to_beacon(const struct remappr_link *link, uint32_t epoch_now)
{
	const uint32_t dwell = rl_period_of(link) * REMAPPR_RADIO_HOP_PERIODS;

	return dwell - (epoch_now - link->beacon_epoch) % dwell;
}

/* Whether a polling node listens for the beacon at about @p beacon_epoch. One
 * beacon in REMAPPR_LINK_POLL_BEACON_EVERY keeps the clock (40 ppm drifts
 * ~5 us in 128 ms) and the hop map current; each listen costs a quiet slot and
 * slower polls around it. Any fixed subset works, so the dwell index is enough. */
static bool poll_listens_at(const struct remappr_link *link, uint32_t beacon_epoch)
{
	const uint32_t dwell = rl_period_of(link) * REMAPPR_RADIO_HOP_PERIODS;

	return (beacon_epoch / dwell) % REMAPPR_LINK_POLL_BEACON_EVERY == 0U;
}

int remappr_link_service(struct remappr_link *link, uint32_t now_us,
			 struct remappr_link_out *out)
{
	if (link == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (link->asleep) {
		return 0; /* power SLEEP: nothing runs until remappr_link_wake */
	}
	/* A held transmitter goes back to receive once the hold no longer applies
	 * (beacon near, poll window closed, link lost): re-emit the listen, which
	 * the unsynced path below needs as much as the synced one. */
	if (link->ptx_held && !rl_ptx_hold_ok(link, now_us)) {
		link->ptx_held = false;
		link->listen_any = false;
	}
	/* The previous pass's uplink has had its ACK verdict (or none came):
	 * whatever this pass sends is attributed afresh. */
	link->kbd_in_flight = false;
	link->mouse_in_flight = false;
	link->gamepad_in_flight = false;
	link->kbd_ext_in_flight = false;
	link->ctrl_in_flight = false;
	rl_poll_expire(link, now_us);

	int acts = 0;

	/* Beacon supervision (§15): silence -> back to the channel hunt.
	 * The session is kept: the dongle holds it across silence (its failsafe
	 * only releases our held HID keys), so a short loss resumes on it
	 * (fast_resume); a longer one re-establishes.
	 *
	 * Held off while a §6 relay reply is in flight (ctrl_pend_len > 0): during
	 * a control burst the node is deaf to beacons in its own reply-TX windows,
	 * so an un-ACKed reply on a lossy link would trip beacon-loss and flap the
	 * link out of LINKED mid-exchange, dropping the sealed reply before it lands
	 * (rl_set_state zeroes ctrl_pend on the LINKED exit — the §6.3 relay verb's
	 * ERR_STATE). The hold is BOUNDED: after CTRL_RETRY_MAX resends the reply is
	 * abandoned (below), which clears ctrl_pend on the LOCAL clock — so a
	 * genuinely dead dongle still trips on the next pass, just after the reply's
	 * retry window. A received downlink or an ACKed reply refreshes
	 * last_beacon_us, so a healthy link never reaches this hold.
	 *
	 * Also held off for cfg.ctrl_grace_us after the last CTRL activity
	 * (last_ctrl_us — a decrypted request or a staged reply): a relayed verb's
	 * reply can fail to STAGE (send_ctrl -> !LINKED) if the link flaps in the
	 * request->process->stage gap, BEFORE ctrl_pend_len goes non-zero — the
	 * window the ctrl_pend_len hold above cannot see. The grace bridges it so the
	 * whole round-trip runs in one LINKED window. Bounded (a dead dongle sends no
	 * more downlinks and stages no replies, so the grace lapses and beacon-loss
	 * trips normally); last_ctrl_us == 0 means no CTRL yet, so no hold at boot. */
	bool ctrl_grace = link->last_ctrl_us != 0U &&
			  (uint32_t)(now_us - link->last_ctrl_us) <
				  link->cfg.ctrl_grace_us;

	if (link->synced && link->ctrl_pend_len == 0U && !ctrl_grace &&
	    (uint32_t)(now_us - link->last_beacon_us) >=
		    link->cfg.beacon_loss_us) {
		link->synced = false;
		rl_clear_handshake(link);
		if (link->bonded) {
			link->fast_resume = link->state == REMAPPR_LINK_LINKED &&
					    link->session.established;
			link->sync_lost_us = now_us;
			acts |= rl_set_state(link, REMAPPR_LINK_SEARCHING);
		} else {
			remappr_pair_dev_reset(&link->pair);
		}
	}

	if (!link->synced) {
		return acts | service_unsynced(link, now_us, out);
	}

	uint32_t epoch_now = rl_epoch_at(link, now_us);

	/* Handshake retry: the §15 contention slot is best-effort, so a lost
	 * REQ/RSP/CONFIRM must not strand the FSM. RE-TRANSMIT the in-flight
	 * frame rather than re-deriving fresh crypto: the dongle re-keys its
	 * pairing side on every new REQ, so re-keying on each retry restarts
	 * the dongle mid-exchange and an already-sent CONFIRM never matches its
	 * transcript — the bond never completes. Only a genuinely failed
	 * exchange starts fresh. */
	/* An unanswered resume past cfg.resume_backoff_after slows to one try per
	 * REMAPPR_LINK_RESUME_SLOW_US: the bond is kept (only a hand pairing or a
	 * sealed REVOKE changes it), the battery is spared, and the node still
	 * comes back once the dongle answers. */
	const bool backed_off = link->state == REMAPPR_LINK_SESSION &&
				link->resume_fail >= link->cfg.resume_backoff_after;
	const uint32_t retry_us = backed_off ? REMAPPR_LINK_RESUME_SLOW_US
					     : link->cfg.retry_periods * rl_period_of(link);

	if (link->pend_len > 0U && link->pend_sent &&
	    (uint32_t)(now_us - link->pend_sent_us) >= retry_us) {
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
			if (link->state == REMAPPR_LINK_SESSION &&
			    link->resume_fail < UINT16_MAX) {
				link->resume_fail++;
			}
			int err = rl_issue_handshake(link);

			if (err < 0) {
				return err;
			}
		}
	}

	/* Rekey threshold (§17): re-run session establishment. */
	if (link->state == REMAPPR_LINK_LINKED &&
	    remappr_session_needs_rekey(&link->session)) {
		acts |= rl_set_state(link, REMAPPR_LINK_SESSION);

		int err = rl_issue_handshake(link);

		if (err < 0) {
			return err;
		}
	}

	/* §6 relay reply retry: a staged reply whose in-slot TX went unACKed is
	 * re-sent at the handshake cadence; after CTRL_RETRY_MAX the relayed reply
	 * is abandoned (the host round-trip has its own timeout) and input is
	 * un-gated. Re-sending the identical sealed bytes is safe: the dongle only
	 * ever missed it (a duplicate it already has is replay-dropped, harmless). */
	if (link->ctrl_pend_len > 0U && link->ctrl_pend_sent &&
	    (uint32_t)(now_us - link->ctrl_pend_sent_us) >=
		    link->cfg.retry_periods * rl_period_of(link)) {
		ctrl_retry(link);
	}

	/* S2: while polling, the last owner slot before a listened-for beacon
	 * (poll_listens_at) stays quiet and the receiver waits on the beacon's
	 * channel (each beacon opens a dwell on a new one). A poll in that slot
	 * kept the radio busy through the beacon (TX, ACK wait and the receive
	 * re-init take ~1.2 ms), so a polling node heard about one beacon a second,
	 * its clock drifted, and around each channel change its polls missed: a
	 * ~7 ms downlink blackout per dwell. */
	if (link->polling && link->state == REMAPPR_LINK_LINKED) {
		const uint32_t to = us_to_beacon(link, epoch_now);

		if (to <= link->cfg.tdma.tick_us * link->cfg.tdma.kbd_every &&
		    poll_listens_at(link, epoch_now + to)) {
			link->listen_any = false;
			return acts | rl_emit_listen(link, out,
						     rl_channel_for_epoch(link, epoch_now + to));
		}
	}

	/* At most one transmission per call (§15 slot discipline). The owner of
	 * the slot we currently sit in gates the TX — see rl_in_owner_slot() for why
	 * a "next slot starts exactly now" test cannot work on real hardware. */
	if (link->pend_len > 0U && !link->pend_sent) {
		if (rl_in_owner_slot(link, epoch_now, REMAPPR_TDMA_CONTENTION)) {
			memcpy(out->tx, link->pend, link->pend_len);
			out->tx_len = link->pend_len;
			out->tx_pipe = link->pend_pipe;
			out->tx_channel = rl_window_channel(link, epoch_now);
			link->pend_sent = true;
			link->pend_sent_us = now_us;
			acts |= REMAPPR_LINK_ACT_TX;
		}
	} else if (link->ctrl_pend_len > 0U && !link->ctrl_pend_sent && !reply_yields(link)) {
		/* §6 relay reply: send in the input-owner slot so the dongle is
		 * listening and HW-ACKs it (the ACK holds beacon supervision; an
		 * off-slot send deafens the beacon and flaps the link). */
		if (rl_in_owner_slot(link, epoch_now, rl_input_owner(link))) {
			memcpy(out->tx, link->ctrl_pend, link->ctrl_pend_len);
			out->tx_len = link->ctrl_pend_len;
			out->tx_pipe = link->ctrl_pend_pipe;
			out->tx_channel = rl_window_channel(link, epoch_now);
			link->ctrl_pend_sent = true;
			link->ctrl_pend_sent_us = now_us;
			link->ctrl_in_flight = true;
			link->ctrl_yielded = false;
			acts |= REMAPPR_LINK_ACT_TX;
		}
	} else if (link->state == REMAPPR_LINK_LINKED &&
		   (link->ctrl_pend_len == 0U || reply_yields(link)) &&
		   input_due(link, now_us)) {
		/* Input waits while a §6 reply is in flight, so the ACK that
		 * retires the reply (remappr_link_tx_acked) is unambiguously its;
		 * a reply waiting for a retry lets it through (reply_yields). */
		if (rl_in_owner_slot(link, epoch_now, rl_input_owner(link))) {
			int r = tx_input(link, now_us, out);

			if (r < 0) {
				return r;
			}
			link->ctrl_yielded = link->ctrl_pend_len > 0U;
			acts |= r;
		}
	} else if (link->state == REMAPPR_LINK_LINKED &&
		   link->ctrl_pend_len == 0U && link->chan_fail_pending != 0U) {
		/* §16 bad-channel report — a low-priority uplink. A keepalive or
		 * real input owed in the same slot wins (the branches above); this
		 * drains in the next free owner slot. Fire-and-forget: cleared on emit,
		 * re-armed by remappr_link_note_tx_fail if the channel keeps failing. */
		if (rl_in_owner_slot(link, epoch_now, rl_input_owner(link))) {
			int r = tx_byte_report(link, now_us, out,
					       REMAPPR_RADIO_REPORT_CHAN_FAIL,
					       link->chan_fail_pending);

			if (r < 0) {
				return r;
			}
			link->chan_fail_pending = 0U;
			acts |= r;
		}
	} else if (link->state == REMAPPR_LINK_LINKED &&
		   link->ctrl_pend_len == 0U && link->role_pending != 0U) {
		/* §5 live role report — the lowest-priority uplink (role changes
		 * are rare and full-state; a deferred report is repaired by the
		 * next one). Cleared on emit, re-armed by remappr_link_set_role. */
		if (rl_in_owner_slot(link, epoch_now, rl_input_owner(link))) {
			int r = tx_byte_report(link, now_us, out,
					       REMAPPR_RADIO_REPORT_ROLE,
					       link->role_pending);

			if (r < 0) {
				return r;
			}
			link->role_pending = 0U;
			acts |= r;
		}
	} else if (link->state == REMAPPR_LINK_LINKED &&
		   link->ctrl_pend_len == 0U && link->battery_pending) {
		/* §5.9 battery report — the lowest-priority uplink of all (charge
		 * moves slowly and the value is full-state, so a deferred report is
		 * stale at worst, never wrong). Cleared on emit, re-armed by
		 * remappr_link_set_battery when the level changes. */
		if (rl_in_owner_slot(link, epoch_now, rl_input_owner(link))) {
			const uint8_t batt[REMAPPR_RADIO_BATTERY_PAYLOAD] = {
				link->battery_soc, link->battery_flags};
			int r = tx_report(link, now_us, out, REMAPPR_RADIO_REPORT_BATTERY,
					  batt, sizeof(batt));

			if (r < 0) {
				return r;
			}
			link->battery_pending = false;
			acts |= r;
		}
	}

	/* S2: while polling, the radio stays transmitting between frames (each
	 * receive/transmit flip is a full re-init, ~0.6 ms, which held 1 ms polls
	 * to one every ~2.3 ms on HW) and only listens around the beacon. */
	bool hold = rl_ptx_hold_ok(link, now_us);

	if (acts & REMAPPR_LINK_ACT_TX) {
		out->tx_hold = hold;
		link->ptx_held = hold;
		if (!hold) {
			link->listen_any = false; /* the radio is back on receive */
		}
	} else if (link->ptx_held && !hold) {
		link->ptx_held = false; /* e.g. the poll window closed this pass */
		link->listen_any = false;
	}
	if (link->ptx_held) {
		return acts; /* a listen now would end the hold */
	}

	/* Keep listening where the next beacon will be. */
	acts |= rl_emit_listen(link, out,
			    rl_channel_for_epoch(link,
					      rl_cur_window_epoch(link, epoch_now) +
						      rl_period_of(link)));
	return acts;
}


/* The radio may stay transmitting after this pass's frame: a poll window is
 * open on a synced link, and the beacon is neither due within the guard (the
 * receiver needs a re-init to hear it) nor just past (its window may carry a
 * downlink). The ACKs refresh supervision meanwhile (remappr_link_tx_acked). */
bool rl_ptx_hold_ok(const struct remappr_link *link, uint32_t now_us)
{
	if (!link->polling || link->state != REMAPPR_LINK_LINKED || !link->synced ||
	    link->asleep) {
		return false;
	}
	const uint32_t slot = link->cfg.tdma.tick_us * link->cfg.tdma.kbd_every;
	const uint32_t dwell = rl_period_of(link) * REMAPPR_RADIO_HOP_PERIODS;
	const uint32_t epoch_now = rl_epoch_at(link, now_us);
	const uint32_t to = us_to_beacon(link, epoch_now);
	const bool before = to <= REMAPPR_LINK_PTX_GUARD_SLOTS * slot &&
			    poll_listens_at(link, epoch_now + to);
	const bool after = dwell - to <= slot && poll_listens_at(link, epoch_now + to - dwell);

	return !before && !after;
}

/* Earliest local time of the next epoch-grid slot for @p owner strictly
 * after a TX we may have just done at @p now (so callers never spin). */
static uint32_t next_slot_local(const struct remappr_link *link,
				enum remappr_tdma_owner owner,
				uint32_t now_us, bool include_now)
{
	uint32_t epoch_now = rl_epoch_at(link, now_us);
	uint32_t from = include_now ? epoch_now : epoch_now + 1U;
	uint32_t slot = 0;

	/* The grid was validated once in remappr_link_init — skip the per-call
	 * re-validation on this per-wakeup path. */
	(void)remappr_tdma_next_slot_prevalidated(&link->cfg.tdma, owner, from,
						  &slot);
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
	if (link->asleep) {
		*at_us = now_us + REMAPPR_LINK_ASLEEP_POLL_US; /* an input event wakes it */
		return REMAPPR_RP_OK;
	}

	if (!link->synced) {
		if (!link->bonded && !link->want_pair) {
			*at_us = now_us + rl_period_of(link); /* idle poll */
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
	uint32_t nb_epoch = rl_cur_window_epoch(link, rl_epoch_at(link, now_us)) +
			    rl_period_of(link);
	uint32_t at = nb_epoch - link->epoch_offset;

	at = earlier(now_us, at,
		     link->last_beacon_us + link->cfg.beacon_loss_us);

	/* A held transmitter must be back on receive before the beacon. */
	if (link->ptx_held) {
		const uint32_t guard = REMAPPR_LINK_PTX_GUARD_SLOTS *
				       link->cfg.tdma.tick_us * link->cfg.tdma.kbd_every;
		const uint32_t epoch_now = rl_epoch_at(link, now_us);
		const uint32_t to = us_to_beacon(link, epoch_now);

		if (poll_listens_at(link, epoch_now + to)) {
			at = earlier(now_us, at, now_us + ((to > guard) ? to - guard : 0U));
		}
	}

	if (link->pend_len > 0U) {
		uint32_t t = link->pend_sent
				     ? link->pend_sent_us +
					       link->cfg.retry_periods *
						       rl_period_of(link)
				     : next_slot_local(link,
						       REMAPPR_TDMA_CONTENTION,
						       now_us, true);

		at = earlier(now_us, at, t);
	}

	if (link->ctrl_pend_len > 0U) {
		uint32_t t = link->ctrl_pend_sent
				     ? link->ctrl_pend_sent_us +
					       link->cfg.retry_periods *
						       rl_period_of(link)
				     : next_slot_local(link,
						       rl_input_owner(link),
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
				     next_slot_local(link, rl_input_owner(link),
						     now_us, false));
		} else if (keepalive_later) {
			uint32_t ka = kt->last_tx_us +
				      remappr_kbd_tx_keepalive_us(kt);
			uint32_t slot = next_slot_local(link,
							rl_input_owner(link), ka,
							true);

			at = earlier(now_us, at, slot);
		}

		/* A pending §16/§5/§5.9 report needs its own owner slot — keepalive
		 * wakes land ON keepalive slots (input wins there), so without this
		 * the report could sit until a keypress happens to free a slot. */
		if (link->chan_fail_pending != 0U || link->role_pending != 0U ||
		    link->battery_pending) {
			at = earlier(now_us, at,
				     next_slot_local(link, rl_input_owner(link),
						     now_us, false));
		}
	}

	*at_us = at;
	return REMAPPR_RP_OK;
}
