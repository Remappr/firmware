/*
 * Remappr dongle app — INTERNAL shared declarations (not a public API).
 *
 * The receiver is split across translation units for navigability: dongle.c is
 * the bring-up + main loop (it owns the hub, the downlink TX queue, the beacon
 * schedule and the IRQ->loop event plumbing); dongle_relay.c is the RUCP §6
 * host<->node control relay. The relay reaches the loop-owned hub + TX queue
 * through these externs, and the loop pumps the relay through host_control_poll()
 * / expire_pending(). The loop is single-threaded and owns the hub, so no locking
 * is involved (radio_crypto.h rule).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DONGLE_INTERNAL_H_
#define REMAPPR_DONGLE_INTERNAL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/dongle_hub.h>

/* Owned by dongle.c (the loop); reached from dongle_relay.c. */
extern struct remappr_hub hub;
void tx_queue_push(const uint8_t *data, uint8_t len);

/* Queue a §6 control-relay downlink for reliable ACK'd unicast delivery to a
 * bonded @pipe (drained in the next beacon window via window_tx_uni, retried by
 * ESB). Use this — not tx_queue_push — for node-addressed control frames so a
 * lost downlink is HW-retransmitted instead of silently dropped. */
void ctrl_dl_push(uint8_t pipe, const uint8_t *data, uint8_t len);

/* Open/close the §17 pairing window (LED + deadline + state); the remote
 * DONGLE-ns OPEN_PAIR_WINDOW verb drives it from the relay. @return reserved
 * pipe (>=0) / REMAPPR_RP_OK on close / negative when all pipes are bonded. */
int dongle_pair_window_set(bool open);

/* The hop map at rest + the roll-out of a CHANGE_CHANNELS plan (channels.c):
 * load after the hub init; tick once per beacon dwell. */
void dongle_channels_load(void);
void dongle_channels_tick(uint32_t period_num);

#if defined(CONFIG_REMAPPR_CONTROL_USB)
/* RUCP §6 relay entry points (dongle_relay.c), pumped by the dongle.c loop. */
void host_control_poll(void);
void expire_pending(uint32_t now_ms);
/* A node answered the dongle's own request (REMAPPR_ORIGIN_SELF). */
void self_reply(const uint8_t *frame, size_t len, uint8_t pipe);
#endif

#endif /* REMAPPR_DONGLE_INTERNAL_H_ */
