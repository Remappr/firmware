/*
 * Remappr 2.4 GHz device output — the radio_link service (plan §13/§15, M7.4).
 *
 * Zephyr glue that drives the pure device link core (radio_link.h): a service
 * thread runs the core's wakeup/service loop against a radio backend (§13 —
 * in-process ESB on single-chip tiers, the SPI coprocessor on split tiers),
 * persists the bond over settings, and exposes the same keyboard output API
 * as hid.h / ble.h (set_key / set_modifiers / submit / ready) so the
 * keyboard_node engine sink fans a settled report to every transport without
 * caring which one is up.
 *
 * native_sim has no radio, so this subsystem is board-enabled only; the
 * decision core underneath is unit-tested on native_sim against the real
 * dongle hub.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RADIO_H_
#define REMAPPR_RADIO_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>
#include <remappr/radio_settings.h>
#include <remappr/relay_stats.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Bring up the radio link: load the stored bond, start the backend and the
 * service thread. With CONFIG_REMAPPR_RADIO_AUTOPAIR an unbonded device
 * arms pairing immediately (the dongle's button still gates the window).
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_radio_init(void);

/** @return true while the link is up (session established — input flows). */
bool remappr_radio_ready(void);

/** This node's own RUCP §6 short relay address (the dongle-assigned pipe for a
 *  direct bond), learned at pairing and persisted. @return the short-id, or 0
 *  if unbonded / unassigned. */
uint16_t remappr_radio_self_short_id(void);

/** Split tier only (CONFIG_REMAPPR_RADIO_SPI): the radio coprocessor's firmware
 *  version, as it answered GET_FW_VERSION after the last link negotiation.
 *  @return false when unknown (no link yet, or a coprocessor without the verb). */
bool remappr_radio_coproc_version(uint8_t out[3]);

/** Radio-link error counters (§20 GET_ERROR_COUNTERS): free-running since
 *  boot. mic_fail = AEAD MIC failures on the session; tx_chan_fail = on-link
 *  unACKed uplinks (§16 CHAN_FAIL reports); resync = LINKED sessions torn back
 *  to SEARCHING. @return 0, or -ENOTSUP on a backend that cannot read them
 *  (the split-tier SPI backend — the counters live on the coprocessor). */
int remappr_radio_error_counters(uint32_t *mic_fail, uint16_t *tx_chan_fail,
				 uint16_t *resync);

/** Relay counters (relay_stats.h): what became of each control frame the
 *  dongle relayed to this node and of each reply, indexed by enum
 *  remappr_relay_stat. Free-running since boot. @return 0, or -ENOTSUP on the
 *  split-tier SPI backend (the relay leg runs on the coprocessor, and no SPI
 *  verb carries these counters yet). */
int remappr_radio_relay_stats(uint16_t out[REMAPPR_RELAY_STAT_COUNT]);

/** Arm/disarm pairing on an unbonded device (overrides AUTOPAIR policy). */
int remappr_radio_pair(bool arm);

#if defined(CONFIG_REMAPPR_RADIO_PHY_DUAL_ROLE)
/** ESB peer (§8.4, radio_link_peer.c): park the link while this half's radio
 *  runs the hub role (@p suspend true), and bring it back afterwards (false).
 *  Parking stops its thread from touching the radio; inputs queued meanwhile
 *  are dropped (a coordinator types through its own host link). Resuming
 *  re-inits the transmit-only PHY and restarts the core from the stored bond,
 *  which the hub role may have changed. Returns once the thread has done it.
 *  @return 0, or -ETIMEDOUT if the thread did not answer in time. */
int remappr_radio_suspend(bool suspend);
#endif

#if defined(CONFIG_REMAPPR_CLUSTER_ESB_PEER)
/** ESB peer (§8.4 time base): the last time sample of the peer link, from a
 *  POLL's echo: the coordinator's node-bus clock (@p epoch_us) at the instant
 *  this node's node-bus clock read @p at_us. @return 0, or -ENODATA before the
 *  first sample. */
int remappr_radio_beacon_time(uint32_t *epoch_us, uint32_t *at_us);
#endif

/** Forget the current dongle bond and re-arm for a fresh pair (P1 re-pair):
 *  drops the bond in RAM and at rest, then the next PAIR_OPEN beacon bonds the
 *  node to a new/replacement dongle — no debugger, no chip-erase. Async (queued
 *  to the link thread). @return 0 on enqueue, negative errno if the queue is
 *  full. The split-tier backend relays it to the radio coprocessor over SPI. */
int remappr_radio_unpair(void);

/** Push this node's live §5 election-role byte (enum remappr_node_role low
 *  byte) to the dongle (REMAPPR_RADIO_REPORT_ROLE) after a node-bus election
 *  or handover, so the §5.9 roster tracks the change without a re-pair. Also
 *  refreshes the value a future re-pair seeds (PAIR_REQ v3). Idempotent;
 *  role 0 (IDLE) is ignored. On the split tier the coprocessor owns the link
 *  and applies it there. @return 0 on enqueue/send, negative errno. */
int remappr_radio_set_role(uint8_t role);

/** Apply a config's radio settings (TBL_RADIO; device-config plan, step 2):
 *  auto-pair, sends per input change, idle keepalive and beacon-loss horizon.
 *  @p s NULL, or a field whose set bit is clear, means the build default.
 *  Callable before remappr_radio_init(): the settings are kept and used from
 *  the start. Auto-pair only arms or disarms pairing while unbonded and only
 *  when no explicit remappr_radio_pair() / _unpair() request stands. On the
 *  split tier the main MCU forwards the settings to the coprocessor now and
 *  again after every link negotiation, so a coprocessor reset keeps them.
 *  @return 0, -EINVAL for an out-of-range field, or a negative errno. */
int remappr_radio_apply_settings(const struct remappr_radio_settings *s);

/** Set or clear a key in the keyboard state (usage 0x04..0x77). */
void remappr_radio_set_key(uint8_t usage, bool pressed);

/** Set the modifier bitmap (HID_KBD_MODIFIER_*). */
void remappr_radio_set_modifiers(uint8_t modifiers);

/**
 * Hand the current keyboard state to the link (full-state NKRO frame; the
 * §15 k-repeat policy and slot timing happen on the service thread).
 * @return 0, or -EAGAIN while the link is down (state is kept either way —
 * the link pushes the latest state when it comes up).
 */
int remappr_radio_submit(void);

/**
 * Hand a fully-built NKRO frame straight to the link, bypassing the local
 * set_key/build accumulation. For the split-tier radio coprocessor, which
 * receives the already-settled 16-byte NKRO state from the main MCU over the
 * SPI link (§14) and injects it into its local link core.
 * @return 0, or -EAGAIN while the link is down (state is kept either way).
 */
int remappr_radio_submit_nkro(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD]);

/**
 * Queue the keyboard usages 0x78..0xA7 (NKRO bitmap bytes 15..20) as the
 * KBD_EXT report. remappr_radio_submit() does this itself; the split-tier
 * coprocessor calls it with what the main MCU sent over SPI. Only a change is
 * queued. @return 0, or a negative errno if the event queue is full.
 */
int remappr_radio_submit_kbd_ext(const uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD]);

/** Queue a mouse delta frame (mouse personalities). */
int remappr_radio_input_mouse(const struct remappr_radio_mouse *m);

/** Queue a gamepad state: the joystick's 17-byte USB report
 *  (REMAPPR_RADIO_GAMEPAD_PAYLOAD), verbatim (input-layout plan §7). Sent
 *  until the dongle ACKs it, newest first. -ENOTSUP on the SPI tier and on
 *  an image that does not pair as a joystick. */
int remappr_radio_input_gamepad(const uint8_t *report);

/** Queue a consumer-control usage (full-state, 0 = release). */
int remappr_radio_input_consumer(uint16_t usage);

/** Queue a system-control usage (full-state, 0 = release). */
int remappr_radio_input_system(uint8_t usage);

/* ---- control relay bridge (RUCP §6) ------------------------------------------
 * The app reaches a wireless node THROUGH the dongle: the dongle seals an
 * app->node control frame as a radio CTRL report, the link core decrypts it, and
 * these two calls move the plaintext 0xE2 frame in and the sealed reply out. Call
 * both from the control dispatch loop (the same thread polling USB/BLE control);
 * the service thread owns the link core, so the reply is queued to it.
 */

/**
 * Drain one inbound control frame relayed from the app via the dongle: a verbatim
 * 0xE2 RUCP frame, already decrypted off the radio session.
 * @return the frame length written to @p buf (>0), 0 if none pending, or -ENOMEM
 * when @p cap is too small for the queued frame.
 */
int remappr_radio_poll_ctrl(uint8_t *buf, size_t cap);

/** Push-delivery alternative to remappr_radio_poll_ctrl(), see below. */
typedef void (*remappr_radio_ctrl_rx_cb)(const uint8_t *frame, size_t len);

/**
 * Route every inbound relayed control frame straight to @p cb instead of the
 * remappr_radio_poll_ctrl() queue — for a host that only FORWARDS the frame
 * (the split-tier radio coprocessor relays it up to the main MCU) and would
 * otherwise need a thread polling that queue. @p cb runs on the radio service
 * thread and must not block. NULL restores the polled queue.
 */
void remappr_radio_set_ctrl_rx_cb(remappr_radio_ctrl_rx_cb cb);

/**
 * Seal @p frame (a verbatim 0xE2 RUCP response, or on an ESB peer link a 0xE3
 * node-bus chunk; <= REMAPPR_RADIO_CTRL_MAX bytes) as a CTRL uplink back to the
 * app via the dongle (or to the peer's mini-hub). Queued to the service thread.
 * @return 0, or a negative errno (oversize / queue full).
 */
int remappr_radio_send_ctrl_reply(const uint8_t *frame, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_RADIO_H_ */
