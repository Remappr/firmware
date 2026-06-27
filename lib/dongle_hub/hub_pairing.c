/*
 * Dongle hub — pairing pipe 0 (§15/§17). The pipe-0 PAIR exchange: a fresh REQ
 * replaces any half-done handshake, a CONFIRM installs the bond on the reserved
 * pipe and shuts the window (one device per button press), and a CONFIRM after
 * PAIRED replays a lost DONE. Split out of hub.c for navigability; cross-TU
 * helpers are the hub_* declarations in hub_internal.h. No file-scope state —
 * everything lives in the caller-owned struct remappr_hub.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/dongle_hub.h>

#include <string.h>

#include "hub_internal.h"

/* Wrap a handshake payload into a full PAIR radio packet in out->tx. */
int hub_tx_pair(struct remappr_hub_out *out, uint8_t pipe,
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

int hub_rx_pairing_pipe(struct remappr_hub *hub, const uint8_t *payload,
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

		return hub_tx_pair(out, REMAPPR_RADIO_PIPE_PAIRING, scratch, n);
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

		int act = hub_tx_pair(out, REMAPPR_RADIO_PIPE_PAIRING, scratch, n);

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
		pp->battery_soc = 0xFFU; /* unknown until the node reports (§5.9) */
		pp->device_type = hub->pairing.device_type;
		/* Assign the RUCP §6 relay short-id at bond time. For a node bonded
		 * directly to the dongle the pipe (1..7) is a stable, unique address;
		 * the host learns it from DONGLE.LIST_NODES. (Node-bus ROUTE_UPDATE
		 * allocation governs the wired mesh, not these direct bonds.) */
		pp->short_id = hub->pair_pipe;
		memcpy(pp->ltk, hub->pairing.ltk, REMAPPR_RADIO_LTK_LEN);

		hub->bond_out.pipe = hub->pair_pipe;
		hub->bond_out.device_type = pp->device_type;
		hub->bond_out.short_id = pp->short_id;
		memcpy(hub->bond_out.ltk, pp->ltk, REMAPPR_RADIO_LTK_LEN);
		out->bond = &hub->bond_out;

		hub->pair_window = false;

		return act | REMAPPR_HUB_ACT_BOND_STORE;
	}

	return REMAPPR_RP_EBADTYPE;
}
