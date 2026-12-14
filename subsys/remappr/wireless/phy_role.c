/*
 * The one owner of the radio in an image with both PHY roles (ESB peer,
 * docs/plans/universal-device-model.md §8.4). The device and hub backends each bring
 * the driver up their own way and install their own event handler; nothing
 * else stops one role's glue from reconfiguring the radio under the other.
 * Every backend call checks REMAPPR_PHY_OWNS() first (radio_phy.h), and a role
 * change stops the radio, so the new role starts from a clean init().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/sys/atomic.h>

#include <remappr/radio_phy.h>

#if defined(CONFIG_REMAPPR_RADIO_PHY_ESB)
#include <esb.h>
#endif

static atomic_t owner = ATOMIC_INIT(REMAPPR_PHY_ROLE_NONE);

int remappr_phy_set_role(enum remappr_phy_role role)
{
	if (role > REMAPPR_PHY_ROLE_HUB) {
		return -EINVAL;
	}
	if (atomic_set(&owner, (atomic_val_t)role) == (atomic_val_t)role) {
		return 0;
	}
#if defined(CONFIG_REMAPPR_RADIO_PHY_ESB)
	esb_disable(); /* the next role's init() brings it up with its handler */
#endif
	return 0;
}

enum remappr_phy_role remappr_phy_get_role(void)
{
	return (enum remappr_phy_role)atomic_get(&owner);
}
