/*
 * Device-side 2.4 GHz link core (§15/§16/§17): the transmitter brain. Pure
 * logic over radio_proto + radio_crypto; the glue owns the radio and the
 * bond persistence.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/radio_link.h>

#include "link_internal.h"

#include <string.h>

/* Core: link state + handshake issuance and the lifecycle/public API. The TDMA
 * math, RX path and TX/service loop live in link_tdma.c / link_rx.c / link_tx.c
 * (cross-TU helpers are the rl_* declarations in link_internal.h). */

/* ---- state + handshake --------------------------------------------------------- */

int rl_set_state(struct remappr_link *link, enum remappr_link_state s)
{
	if (link->state == s) {
		return 0;
	}
	/* A staged §6 reply is sealed under the session that ends with this LINKED
	 * window (supervision trip, rekey, dongle REVOKE, unpair). Drop it so a
	 * re-established/re-keyed session never TXes a frame the dongle cannot open
	 * — which would burn its §17 abuse budget and tear the link down. */
	/* A sync loss that may resume on the same session keeps the staged replies
	 * until the hunt ends: LINKED again sends them, anything else drops them. */
	const bool keep_ctrl = link->state == REMAPPR_LINK_LINKED &&
			       s == REMAPPR_LINK_SEARCHING && link->fast_resume;

	if (link->state == REMAPPR_LINK_SEARCHING && s != REMAPPR_LINK_LINKED) {
		link->fast_resume = false;
		if (link->ctrl_pend_len > 0U) {
			link->stat_relay[REMAPPR_RELAY_TX_LINK_LOST]++;
		}
		rl_ctrl_clear(link);
	}
	if (link->state == REMAPPR_LINK_LINKED) {
		if (!keep_ctrl) {
			if (link->ctrl_pend_len > 0U) {
				link->stat_relay[REMAPPR_RELAY_TX_LINK_LOST]++;
			}
			rl_ctrl_clear(link);
		}
		rl_kbd_collapse(link);
		/* A kept mouse frame is sealed under the ending session too. */
		link->mouse_resend = false;
		link->mouse_in_flight = false;
		rl_gamepad_link_lost(link);
		rl_kbd_ext_link_lost(link);
		if (s == REMAPPR_LINK_SEARCHING) {
			link->stat_resync++; /* §20 observability counter */
			/* Hunt from the top: the map just lost is the best guess. */
			link->scan_pos = 0U;
			link->scan_active = false;
		}
	}
	link->state = s;
	return REMAPPR_LINK_ACT_STATE;
}

int rl_emit_listen(struct remappr_link *link, struct remappr_link_out *out,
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
int rl_queue_handshake(struct remappr_link *link, uint8_t pipe,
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

void rl_clear_handshake(struct remappr_link *link)
{
	link->pend_len = 0U;
	link->pend_sent = false;
}

void rl_ctrl_clear(struct remappr_link *link)
{
	link->ctrl_pend_len = 0U;
	link->ctrl_pend_retries = 0U;
	link->ctrl_q_head = 0U;
	link->ctrl_q_count = 0U;
}

void rl_poll_open(struct remappr_link *link, uint32_t now_us)
{
	if (link->cfg.poll_us == 0U) {
		return;
	}
	if (!link->kbd_tx.ever_sent) {
		remappr_kbd_tx_change(&link->kbd_tx); /* polls need a state frame to repeat */
	}
	link->polling = true;
	link->poll_until_us = now_us + link->cfg.poll_linger_us;
	/* A TX lands a little after its owner slot opens, so "poll_us since the
	 * last TX" falls just past the slot poll_us later and the poll slipped a
	 * whole slot (HW: 1 ms polls went out every 2 ms). Half a slot spacing of
	 * slack keeps it on the intended slot. */
	const uint32_t half_slot = link->cfg.tdma.tick_us * link->cfg.tdma.kbd_every / 2U;

	link->kbd_tx.poll_us = (link->cfg.poll_us > half_slot) ? link->cfg.poll_us - half_slot
								: 1U;
}

void rl_poll_expire(struct remappr_link *link, uint32_t now_us)
{
	if (link->polling && link->ctrl_pend_len == 0U &&
	    (int32_t)(now_us - link->poll_until_us) >= 0) {
		link->polling = false;
		link->kbd_tx.poll_us = 0U;
	}
}

void remappr_link_set_poll(struct remappr_link *link, uint32_t poll_us, uint32_t linger_us)
{
	if (link == NULL) {
		return;
	}
	link->cfg.poll_us = poll_us;
	link->cfg.poll_linger_us = linger_us;
	if (poll_us == 0U) {
		link->polling = false;
		link->kbd_tx.poll_us = 0U;
	}
}

/* (Re-)issue the handshake frame the current state owes: PAIR_REQ while
 * pairing is armed, SESSION_REQ while resuming. Fresh crypto each time —
 * a retry is a new exchange, not a byte-replay. */
int rl_issue_handshake(struct remappr_link *link)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	int n;

	if (link->state == REMAPPR_LINK_UNPAIRED && link->want_pair) {
		remappr_pair_dev_reset(&link->pair);
		n = remappr_pair_dev_start(&link->pair, link->cfg.device_type,
					   link->cfg.proto_min,
					   link->cfg.proto_max,
					   link->cfg.device_id,
					   link->cfg.node_role, payload,
					   sizeof(payload));
		return rl_queue_handshake(link, REMAPPR_RADIO_PIPE_PAIRING,
				       payload, n);
	}

	if (link->state == REMAPPR_LINK_SESSION) {
		n = remappr_session_dev_start(&link->session, payload,
					      sizeof(payload));
		return rl_queue_handshake(link, link->bond.link.pipe, payload, n);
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
	rl_gamepad_reset(link);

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
	if (link->cfg.ctrl_grace_us == 0U) {
		link->cfg.ctrl_grace_us = REMAPPR_LINK_CTRL_GRACE_US_DEFAULT;
	}
	if (link->cfg.retry_periods == 0U) {
		link->cfg.retry_periods = REMAPPR_LINK_RETRY_PERIODS_DEFAULT;
	}
	if (link->cfg.resume_backoff_after == 0U) {
		link->cfg.resume_backoff_after = REMAPPR_LINK_RESUME_BACKOFF_DEFAULT;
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
	rl_scan_rebuild(link);
	return REMAPPR_RP_OK;
}

void remappr_link_set_tuning(struct remappr_link *link, uint32_t keepalive_us,
			     uint32_t beacon_loss_us, uint8_t repeats)
{
	if (link == NULL) {
		return;
	}
	link->cfg.kbd_tx.keepalive_us =
		keepalive_us ? keepalive_us : REMAPPR_RADIO_KEEPALIVE_US_DEFAULT;
	link->cfg.beacon_loss_us =
		beacon_loss_us ? beacon_loss_us : REMAPPR_LINK_BEACON_LOSS_US_DEFAULT;
	link->cfg.kbd_tx.repeats = repeats ? repeats : REMAPPR_RADIO_KBD_REPEATS_DEFAULT;
	link->cfg.input_repeats = repeats ? repeats : REMAPPR_LINK_INPUT_REPEATS_DEFAULT;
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
		rl_clear_handshake(link);
	}
	return REMAPPR_RP_OK;
}

void remappr_link_sleep(struct remappr_link *link)
{
	if (link == NULL) {
		return;
	}
	link->asleep = true;
	link->scan_active = false;
	link->ptx_held = false; /* the radio is off; wake re-emits the listen */
}

void rl_drift_learn(struct remappr_link *link, uint32_t offset, uint32_t now_us)
{
	const uint32_t span = now_us - link->drift_anchor_us;

	if (!link->drift_anchor_set) {
		link->drift_anchor_off = offset;
		link->drift_anchor_us = now_us;
		link->drift_anchor_set = true;
		return;
	}
	if (span < REMAPPR_LINK_DRIFT_WINDOW_US) {
		return;
	}

	const int64_t moved = (int32_t)(offset - link->drift_anchor_off);
	const int64_t ppb = moved * 1000000000LL / (int64_t)span;

	link->drift_anchor_off = offset;
	link->drift_anchor_us = now_us;
	if (ppb > REMAPPR_LINK_DRIFT_MAX_PPB || ppb < -REMAPPR_LINK_DRIFT_MAX_PPB) {
		return; /* a jump (dongle restart / epoch re-zero), not drift */
	}
	link->drift_ppb = link->drift_valid ? (int32_t)((3 * (int64_t)link->drift_ppb + ppb) / 4)
					    : (int32_t)ppb;
	link->drift_valid = true;
}

/* Shift the epoch by whole dwells: +1, then -1 (two back), then home. */
void rl_wake_probe_step(struct remappr_link *link)
{
	static const int8_t shift[] = {[1] = 1, [2] = -2, [3] = 1};
	const uint32_t dwell = rl_period_of(link) * REMAPPR_RADIO_HOP_PERIODS;

	if (link->wake_probe == 0U || link->wake_probe >= sizeof(shift)) {
		link->wake_probe = 0U;
		return;
	}
	link->epoch_offset += (uint32_t)((int32_t)shift[link->wake_probe] * (int32_t)dwell);
	link->wake_probe = (link->wake_probe + 1U < sizeof(shift)) ? link->wake_probe + 1U : 0U;
}

int remappr_link_wake(struct remappr_link *link, uint32_t now_us,
		      struct remappr_link_out *out)
{
	if (link == NULL || out == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (!link->asleep) {
		return 0;
	}
	link->asleep = false;
	/* The PHY was off: whatever it was tuned to is gone. */
	link->listen_any = false;
	if (!link->synced) {
		return 0; /* the next service pass hunts, from the remembered map */
	}
	/* Predict the dongle's clock across the sleep with the learnt drift. */
	const uint32_t slept = now_us - link->last_beacon_us;

	if (link->drift_valid && slept < 0x80000000U) {
		link->epoch_offset += (uint32_t)(int32_t)((int64_t)link->drift_ppb * slept /
							   1000000000LL);
	}
	/* Beacons went unheard on purpose: supervision starts over now, and the
	 * session watch must not read the sleep as a dropped session. If the first
	 * uplinks go unACKed the neighbouring dwells are tried (wake probe). */
	link->last_beacon_us = now_us;
	link->wake_probe = 1U;
	link->uplink_acked = false;
	link->session_miss = 0U;
	return rl_emit_listen(link, out, rl_window_channel(link, rl_epoch_at(link, now_us)));
}

bool remappr_link_asleep(const struct remappr_link *link)
{
	return link != NULL && link->asleep;
}

int remappr_link_unpair(struct remappr_link *link)
{
	if (link == NULL) {
		return REMAPPR_RP_EINVAL;
	}
	if (link->state == REMAPPR_LINK_UNPAIRED && !link->bonded) {
		/* Already factory-new: just (re-)arm for a fresh pair. */
		link->want_pair = true;
		return REMAPPR_RP_OK;
	}

	/* Scrub crypto material BEFORE the wipe so no PSA key handles leak and no
	 * stale session/pairing secrets linger (mirrors remappr_link_reset). */
	remappr_session_reset(&link->session);
	remappr_pair_dev_reset(&link->pair);

	/* Re-initialize to the factory-new state — config preserved, bond and all
	 * sync/scan/input state cleared — then arm so the next PAIR_OPEN beacon
	 * starts a fresh TOFU handshake (UNPAIRED + want_pair, exactly the path a
	 * factory-new autopair node takes). cfg is already defaulted, so init's
	 * "== 0 => default" checks are all no-ops and validation cannot fail. */
	struct remappr_link_config cfg = link->cfg;
	/* The §20 error counters are "since boot", not "since this bond". */
	uint32_t mic_fail = link->stat_mic_fail;
	uint16_t tx_chan_fail = link->stat_tx_chan_fail;
	uint16_t resync = link->stat_resync;
	int err = remappr_link_init(link, &cfg, NULL);

	if (err != REMAPPR_RP_OK) {
		return err;
	}
	link->stat_mic_fail = mic_fail;
	link->stat_tx_chan_fail = tx_chan_fail;
	link->stat_resync = resync;
	link->want_pair = true;
	return REMAPPR_RP_OK;
}
