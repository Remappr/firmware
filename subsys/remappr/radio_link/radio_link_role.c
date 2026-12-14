// Pattern check: Observer (Tier 1) — applied — the radio link registers itself in the node bus role observer list (subsys/remappr/node_bus/include/remappr/node_bus.h)
/*
 * Remappr radio link — follows this node's cluster role (§5, one topology
 * model on two transports). A live election promotion or demotion on the node
 * bus is reported up the 2.4 GHz link, so the dongle's roster tracks the
 * master without a re-pair; otherwise it keeps the role the node paired with
 * and GET_MASTER can name a follower. The backend keeps its own output bits
 * (USB / RADIO). The role a node boots with fires no observer: the image
 * pushes that one itself once the bus is up.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_bus.h>
#include <remappr/radio.h>

static void radio_role_changed(uint8_t role)
{
	(void)remappr_radio_set_role(role);
}

REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(remappr_radio_role, radio_role_changed);
