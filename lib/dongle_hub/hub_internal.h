/*
 * Remappr dongle hub — INTERNAL shared declarations (not a public API).
 *
 * The hub is split across translation units for navigability: hub.c is the core
 * receiver brain (merge / init / RX dispatch / tick / beacon + bonded-pipe input
 * routing); hub_pairing.c owns the pipe-0 PAIR exchange; hub_relay.c owns the
 * §6/§6.4 RUCP control relay and the §5.9 node directory. The few helpers that
 * cross those TU boundaries lose their `static` and are declared here with a
 * `hub_` prefix so the generic names (pipe_valid, tx_pair, ...) do not leak into
 * the firmware's global symbol namespace (the radio_link/behavior split idiom).
 * Module-private helpers stay `static` in their own TU. All state lives in the
 * caller-owned struct remappr_hub (see <remappr/dongle_hub.h>) — no file-scope
 * statics anywhere.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DONGLE_HUB_INTERNAL_H_
#define REMAPPR_DONGLE_HUB_INTERNAL_H_

#include <remappr/dongle_hub.h>

/* ---- shared pipe predicate (defined in hub.c core) ------------------------ */
bool hub_pipe_valid(uint8_t pipe);

/* ---- pairing pipe 0 (hub_pairing.c) --------------------------------------- */
/* Wrap a handshake payload into a full PAIR radio packet in out->tx. */
int hub_tx_pair(struct remappr_hub_out *out, uint8_t pipe,
		const uint8_t *payload, int payload_len);
int hub_rx_pairing_pipe(struct remappr_hub *hub, const uint8_t *payload,
			size_t len, struct remappr_hub_out *out);

#endif /* REMAPPR_DONGLE_HUB_INTERNAL_H_ */
