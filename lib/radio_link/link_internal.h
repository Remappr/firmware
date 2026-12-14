/*
 * Remappr radio link — INTERNAL shared declarations (not a public API).
 *
 * The link state machine is split across translation units for navigability
 * (link.c core + link_tdma.c / link_rx.c / link_tx.c). Functions that cross
 * those TU boundaries lose their `static` and are declared here with an `rl_`
 * prefix so the generic helper names (set_state, period_of, ...) do not leak
 * into the firmware's global symbol namespace. Module-private helpers stay
 * `static` in their own TU. All state is in the caller-owned struct
 * remappr_link (see <remappr/radio_link.h>) — no file-scope statics.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RADIO_LINK_INTERNAL_H_
#define REMAPPR_RADIO_LINK_INTERNAL_H_

#include <remappr/radio_link.h>

/* ---- TDMA timing/channel math (link_tdma.c) ------------------------------ */
uint32_t rl_period_of(const struct remappr_link *link);
uint32_t rl_epoch_at(const struct remappr_link *link, uint32_t local_us);
bool rl_in_owner_slot(const struct remappr_link *link, uint32_t epoch_now,
		      enum remappr_tdma_owner owner);
uint8_t rl_channel_for_epoch(const struct remappr_link *link, uint32_t epoch_us);
uint32_t rl_cur_window_epoch(const struct remappr_link *link, uint32_t epoch_now);
uint8_t rl_window_channel(const struct remappr_link *link, uint32_t epoch_now);
enum remappr_tdma_owner rl_input_owner(const struct remappr_link *link);
/* Gamepad state (link_tx.c): neutral and quiet at init; on leaving LINKED a
 * state off neutral is owed again (the dongle failsafe neutralised it). */
void rl_gamepad_reset(struct remappr_link *link);
void rl_gamepad_link_lost(struct remappr_link *link);
void rl_kbd_ext_link_lost(struct remappr_link *link);

/* ---- state + handshake (link.c core) ------------------------------------- */
int rl_set_state(struct remappr_link *link, enum remappr_link_state s);
int rl_emit_listen(struct remappr_link *link, struct remappr_link_out *out,
		   uint8_t channel);
int rl_queue_handshake(struct remappr_link *link, uint8_t pipe,
		       const uint8_t *payload, int payload_len);
void rl_clear_handshake(struct remappr_link *link);

/* link_scan.c — remembered channels + the unsynced hunt order. */
void rl_scan_rebuild(struct remappr_link *link);
uint8_t rl_scan_next(struct remappr_link *link);
int rl_chanmem_adopt(struct remappr_link *link);

/* link.c — clock drift (for the wake prediction) and the wake probe. */
void rl_drift_learn(struct remappr_link *link, uint32_t offset, uint32_t now_us);
void rl_wake_probe_step(struct remappr_link *link);
int rl_issue_handshake(struct remappr_link *link);
/* Drop the whole staged §6 reply — the in-flight ctrl_pend head AND the ctrl_q
 * FRAG tail behind it. A LINKED exit (the reply is sealed under the ending
 * session) or a superseding inbound request invalidates the entire chain. */
void rl_ctrl_clear(struct remappr_link *link);
/* S2 poll window: a relayed request or a retired reply frame (re)opens it for
 * poll_linger_us from @p now_us; rl_poll_expire closes it once that has passed
 * with no reply staged. */
void rl_poll_open(struct remappr_link *link, uint32_t now_us);
/* The radio is back on receive this many keyboard-slot spacings before a
 * beacon while a poll window holds it transmitting. */
#define REMAPPR_LINK_PTX_GUARD_SLOTS 2U
/* While polling, the receiver waits for the beacon of one dwell in this many
 * (link speed plan S2); across the other dwell starts the polls go on. */
#define REMAPPR_LINK_POLL_BEACON_EVERY 4U
bool rl_ptx_hold_ok(const struct remappr_link *link, uint32_t now_us);
void rl_poll_expire(struct remappr_link *link, uint32_t now_us);
/* Fold the queued keyboard states into the newest one, which goes on the air.
 * Off the link only the latest state matters (it is pushed on resume). */
void rl_kbd_collapse(struct remappr_link *link);

#endif /* REMAPPR_RADIO_LINK_INTERNAL_H_ */
