// Pattern check: no GoF pattern (-) — rejected — a role switch function with guard clauses and one boot hook
/*
 * ESB peer link: which role this half's one radio plays (docs/universal-device-
 * model.md §8.4). The coordinator parks its device link and runs the mini-hub;
 * the follower keeps the device link. The device role owns the radio from boot,
 * so the device link starts as it does on any radio node.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/hid_sink.h>
#include <remappr/host_link.h>
#endif
#include <remappr/peer.h>
#include <remappr/peer_bond.h>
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

/* The device role's pairing arm has no deadline of its own. */
static void disarm_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)remappr_radio_pair(false); /* refused once bonded: nothing to end */
}

static K_WORK_DELAYABLE_DEFINE(disarm_work, disarm_fn);

static int dev_pair(uint8_t seconds)
{
	int err;

	if (seconds == 0U) {
		(void)k_work_cancel_delayable(&disarm_work);
		return remappr_radio_pair(false);
	}
	/* One bonded peer per port: a bonded half forgets it, which also arms. */
	err = (remappr_radio_self_short_id() != 0U) ? remappr_radio_unpair()
						     : remappr_radio_pair(true);
	if (err) {
		return err;
	}
	(void)k_work_reschedule(&disarm_work, K_SECONDS(seconds));
	LOG_INF("Peer pairing armed for %u s", seconds);
	return 0;
}

/* Until when this half pairs as the hub (uptime ms), 0 = not. */
static atomic_t pair_hub_until;

bool remappr_peer_esb_pairing_hub(void)
{
	const uint32_t until = (uint32_t)atomic_get(&pair_hub_until);

	return until != 0U && (int32_t)(until - k_uptime_get_32()) > 0;
}

/* A host link of this half's own (USB, BLE), not the cluster uplink. */
static bool own_host_link(void)
{
#if defined(CONFIG_REMAPPR_HOST_LINK)
	return remappr_host_link_own_ready();
#else
	return false;
#endif
}

int remappr_peer_pair(uint8_t seconds)
{
	const enum remappr_phy_role cur = remappr_phy_get_role();
	const uint32_t ms = (uint32_t)seconds * 1000U;

	if (cur == REMAPPR_PHY_ROLE_NONE) {
		return -ENODEV;
	}
	if (seconds == 0U) {
		atomic_set(&pair_hub_until, 0);
		return (cur == REMAPPR_PHY_ROLE_HUB) ? remappr_peer_hub_pair(0U) : dev_pair(0U);
	}
	if (cur != REMAPPR_PHY_ROLE_HUB && !own_host_link()) {
		return dev_pair(seconds);
	}
	/* The hub's side: the esb-peer port turns the radio while this holds,
	 * and the queued window opens when the mini-hub starts. */
	atomic_set(&pair_hub_until, (atomic_val_t)((k_uptime_get_32() + ms) | 1U));
	return remappr_peer_hub_pair(ms);
}

int remappr_peer_forget(void)
{
	if (remappr_phy_get_role() != REMAPPR_PHY_ROLE_HUB) {
		return -EPERM; /* the member's side keeps its bond (ruling F-f) */
	}
	/* The mini-hub loads its one bond at start: stop it, delete the bond (the
	 * record shared with the device link), and start it unbonded. */
	int err = remappr_peer_hub_stop();

	if (err != 0) {
		remappr_peer_hub_start(); /* keep the hub running, bond and all */
		return err;
	}
	err = settings_delete(REMAPPR_PEER_BOND_KEY);
	remappr_peer_hub_start();
	if (err != 0 && err != -ENOENT) {
		LOG_ERR("Peer bond not deleted (%d)", err);
		return err;
	}
	LOG_INF("Peer forgotten");
	return 0;
}

/* Before the app brings the device link up. */
static int peer_esb_boot(void)
{
	remappr_peer_hub_set_input_cb(remappr_peer_input_rx); /* member input, part 4 */
	return remappr_phy_set_role(REMAPPR_PHY_ROLE_DEV);
}

SYS_INIT(peer_esb_boot, APPLICATION, 0);
