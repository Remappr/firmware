// Pattern check: no GoF pattern (-) — rejected — a role switch function with guard clauses and one boot hook
/*
 * ESB peer link: which role this half's one radio plays (docs/universal-device-
 * model.md §8.4). The coordinator parks its device link and runs the mini-hub;
 * the follower keeps the device link. The device role owns the radio from boot,
 * so the device link starts as it does on any radio node.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/init.h>
#include <zephyr/logging/log.h>

#include <remappr/peer_esb.h>
#include <remappr/radio.h>
#include <remappr/radio_phy.h>

LOG_MODULE_REGISTER(remappr_peer_esb, LOG_LEVEL_INF);

int remappr_peer_esb_set_role(enum remappr_phy_role role)
{
	if (role == remappr_phy_get_role()) {
		return 0;
	}
	if (role == REMAPPR_PHY_ROLE_HUB) {
		int err = remappr_radio_suspend(true);

		if (err) {
			LOG_ERR("Device link did not park (%d)", err);
			return err;
		}
		(void)remappr_phy_set_role(REMAPPR_PHY_ROLE_HUB);
		remappr_peer_hub_start();
		LOG_INF("Radio: hub role");
		return 0;
	}

	int err = remappr_peer_hub_stop();

	if (err) {
		LOG_ERR("Mini-hub did not stop (%d)", err);
		return err;
	}
	(void)remappr_phy_set_role(role);
	if (role != REMAPPR_PHY_ROLE_DEV) {
		return 0;
	}
	LOG_INF("Radio: device role");
	return remappr_radio_suspend(false);
}

/* Before the app brings the device link up. */
static int peer_esb_boot(void)
{
	return remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV);
}

SYS_INIT(peer_esb_boot, APPLICATION, 0);
