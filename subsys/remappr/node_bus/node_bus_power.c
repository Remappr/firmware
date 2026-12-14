/*
 * §5.8 cluster power on the node bus (docs/plans/universal-device-model.md).
 *
 * Each HEARTBEAT carries one power byte (caps POWER_LEVEL): the sender's
 * applied level and HELD. Upward, HELD is this node's own holds, which already
 * include each child's HELD (counted here as one power-service hold per child),
 * so a hold anywhere in a subtree reaches the coordinator hop by hop. Downward,
 * the level is what this node applies, so a follower that follows its parent
 * passes the coordinator's level on to its own children.
 *
 * A parent also counts every input event from a child as activity, and goes no
 * deeper than SLEEP while a child is joined: system off is woken by its own
 * inputs only, never over the link.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/power_svc.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* Own input keeps a follower ACTIVE this long: its input reaches the parent
 * after a heartbeat the parent sent before it, which still names the old level. */
#define NB_POWER_GRACE_MS (2U * (uint32_t)CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_MS)

static atomic_t follow_wanted;
static uint8_t followed = REMAPPR_POWER_NO_LEADER;
static enum remappr_power_level capped = REMAPPR_POWER_OFF;

int remappr_node_bus_set_power_follow(bool follow)
{
	atomic_set(&follow_wanted, follow ? 1 : 0);
	return 0;
}

uint8_t nb_power_tx_byte(void)
{
	const uint8_t lvl = (uint8_t)remappr_power_svc_level() & REMAPPR_NODE_HB_POWER_LEVEL_MASK;

	return lvl | (remappr_power_svc_held() ? REMAPPR_NODE_HB_POWER_HELD : 0U);
}

/* A child's HELD edge is one hold of ours (released on its next clear byte or
 * when it departs). */
static void nb_power_child(struct nb_port *p, bool held)
{
	if (held == p->power_held) {
		return;
	}
	p->power_held = held;
	remappr_power_svc_hold(held);
	LOG_DBG("%s: child %s", p->name, held ? "holds" : "released");
}

void nb_power_rx(struct nb_port *p, uint8_t power)
{
	if (p->dir == NB_DOWNSTREAM) {
		nb_power_child(p, (power & REMAPPR_NODE_HB_POWER_HELD) != 0U);
		return;
	}
	p->power_level = power & REMAPPR_NODE_HB_POWER_LEVEL_MASK;
	p->power_seen = true;
}

void nb_power_departed(struct nb_port *p)
{
	nb_power_child(p, false);
	p->power_seen = false;
}

void nb_power_input(void)
{
	remappr_power_svc_activity();
}

/* The level to follow now: the parent's, while the keyboard asks to follow and
 * the parent link is up and has told us one. */
static uint8_t nb_power_leader(void)
{
	if (atomic_get(&follow_wanted) == 0 || nb_upstream < 0) {
		return REMAPPR_POWER_NO_LEADER;
	}
	const struct nb_port *up = &nb_ports[nb_upstream];

	return (up->ready && up->power_seen) ? up->power_level : REMAPPR_POWER_NO_LEADER;
}

void nb_power_service(void)
{
	const uint8_t leader = nb_power_leader();

	if (leader != followed) {
		if (followed == REMAPPR_POWER_NO_LEADER || leader == REMAPPR_POWER_NO_LEADER) {
			LOG_INF("Cluster power: %s", (leader == REMAPPR_POWER_NO_LEADER)
							     ? "own clock"
							     : "following the coordinator");
		}
		followed = leader;
		remappr_power_svc_follow(leader, NB_POWER_GRACE_MS);
	}

	bool child = false;

	for (int i = 0; i < NB_PORT_COUNT; i++) {
		child |= (nb_ports[i].dir == NB_DOWNSTREAM && nb_ports[i].ready);
	}
	const enum remappr_power_level cap = child ? REMAPPR_POWER_SLEEP : REMAPPR_POWER_OFF;

	if (cap != capped) {
		capped = cap;
		remappr_power_svc_set_cap(cap);
	}
}
