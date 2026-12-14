// Pattern check: no GoF pattern (-) — rejected — two system actions the mouse and joystick each carried a copy of, now one function
/*
 * Remappr device runtime — the system actions a node does without its host
 * link (see remappr/device_runtime.h): show the charge, forget the dongle.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/logging/log.h>

#include <remappr/battery_svc.h>
#include <remappr/behavior_table.h>
#include <remappr/device_runtime.h>
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
#include <remappr/peer.h>
#endif

LOG_MODULE_REGISTER(remappr_devrt, CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL);

int remappr_device_runtime_unpair(void)
{
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* On a split tier the radio core relays it to the coprocessor. */
	const int err = remappr_radio_unpair();

	if (err != 0) {
		LOG_WRN("Unpair not queued (%d)", err);
		return err;
	}
	LOG_INF("Unpair: forgetting the dongle, pairing afresh");
	return 0;
#else
	LOG_INF("Unpair: no radio link; nothing to forget");
	return -ENOTSUP;
#endif
}

bool remappr_device_runtime_system_action(uint8_t action)
{
	if (action == REMAPPR_SYS_BATTERY_SHOW) {
		/* No battery service (no source): nothing to show. */
		remappr_battery_svc_show();
		return true;
	}
	if (action == REMAPPR_SYS_UNPAIR) {
		(void)remappr_device_runtime_unpair();
		return true;
	}
#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
	if (action == REMAPPR_SYS_PEER_PAIR) {
		const int err = remappr_peer_pair(CONFIG_REMAPPR_CLUSTER_PEER_PAIR_S);

		if (err != 0) {
			LOG_WRN("Peer pairing not started (%d)", err);
		}
		return true;
	}
#endif
	return false;
}
