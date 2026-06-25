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
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_DONGLE_INTERNAL_H_
#define REMAPPR_DONGLE_INTERNAL_H_

#include <stdint.h>

#include <remappr/dongle_hub.h>

/* Owned by dongle.c (the loop); reached from dongle_relay.c. */
extern struct remappr_hub hub;
void tx_queue_push(const uint8_t *data, uint8_t len);

#if defined(CONFIG_REMAPPR_CONTROL_USB)
/* RUCP §6 relay entry points (dongle_relay.c), pumped by the dongle.c loop. */
void host_control_poll(void);
void expire_pending(uint32_t now_ms);
#endif

#endif /* REMAPPR_DONGLE_INTERNAL_H_ */
