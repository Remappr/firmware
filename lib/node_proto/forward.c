/*
 * Remappr node-bus packet forwarding decision (see lib/node_proto/include/remappr/node_proto.h,
 * §11). Pure: classify a deframed packet as consume / forward / flood / drop and
 * apply the hop-limit TTL. The caller maps the verdict to physical ports.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>

enum remappr_fwd remappr_forward_input(bool is_main)
{
	/* Input events terminate at the main; everyone else relays upstream. */
	return is_main ? REMAPPR_FWD_CONSUME : REMAPPR_FWD_FORWARD;
}

enum remappr_fwd remappr_forward_control(struct remappr_ctrl_header *h,
					 uint16_t my_node_id)
{
	if (h == NULL) {
		return REMAPPR_FWD_DROP;
	}

	/* Unicast addressed to us: deliver, never relay. */
	if (h->dst == my_node_id && h->dst != REMAPPR_CTRL_BROADCAST) {
		return REMAPPR_FWD_CONSUME;
	}

	if (h->dst == REMAPPR_CTRL_BROADCAST) {
		/* Broadcast targets us too; relay only while the TTL allows. */
		if (h->hop_limit == 0) {
			return REMAPPR_FWD_CONSUME;
		}
		h->hop_limit = (uint8_t)(h->hop_limit - 1);
		return REMAPPR_FWD_FLOOD;
	}

	/* Unicast to someone else: relay toward them, honouring the TTL. */
	if (h->hop_limit == 0) {
		return REMAPPR_FWD_DROP;
	}
	h->hop_limit = (uint8_t)(h->hop_limit - 1);
	return REMAPPR_FWD_FORWARD;
}
