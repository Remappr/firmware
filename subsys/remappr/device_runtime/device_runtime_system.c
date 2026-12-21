// Pattern check: no GoF pattern (-) — rejected — two system actions the mouse and joystick each carried a copy of, now one function
/*
 * Remappr device runtime — the system actions a node does without its host
 * link (see remappr/device_runtime.h): show the charge, forget the dongle.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/reboot.h>

#include <remappr/battery_svc.h>
#include <remappr/behavior_table.h>
#include <remappr/device_runtime.h>
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_PEER)
#include <remappr/peer.h>
#endif
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
#include <remappr/config_store.h>
#include <remappr/device_config.h>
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

#if defined(CONFIG_SETTINGS)
struct first_key {
	bool found;
	char key[SETTINGS_MAX_NAME_LEN + 1]; /* relative to the tree, "" = the tree */
};

/* Copy the first key found, then stop: never delete while the backend walks. */
static int first_key_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
			void *param)
{
	struct first_key *f = param;

	ARG_UNUSED(len);
	ARG_UNUSED(read_cb);
	ARG_UNUSED(cb_arg);
	f->found = true;
	strncpy(f->key, (key != NULL) ? key : "", SETTINGS_MAX_NAME_LEN);
	f->key[SETTINGS_MAX_NAME_LEN] = '\0';
	return 1;
}

/* Delete every setting under @p tree, one per walk. */
static int wipe_tree(const char *tree)
{
	struct first_key f;
	char name[SETTINGS_MAX_NAME_LEN + 1];

	for (int i = 0; i < 1024; i++) { /* bound: a delete that never lands */
		f.found = false;
		(void)settings_load_subtree_direct(tree, first_key_cb, &f);
		if (!f.found) {
			return 0;
		}
		const int n = snprintf(name, sizeof(name), "%s%s%s", tree, f.key[0] ? "/" : "",
				       f.key);

		if (n < 0 || n >= (int)sizeof(name)) {
			return -ENAMETOOLONG;
		}
		int err = settings_delete(name);

		if (err != 0) {
			return err;
		}
	}
	return -EIO;
}
#endif

int remappr_device_runtime_factory_wipe(void)
{
	int err = 0;

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
	if (remappr_config_store_wipe(remappr_device_config_store()) != REMAPPR_STORE_OK) {
		err = -EIO;
	}
#endif
#if defined(CONFIG_SETTINGS)
	int rc = settings_subsys_init();

	if (rc == 0) {
		rc = wipe_tree("remappr");
	}
	if (rc == 0) {
		rc = wipe_tree("bt");
	}
	if (rc != 0) {
		err = rc;
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC) && defined(CONFIG_REMAPPR_RADIO_SPI)
	/* Split tier: the dongle bond is the coprocessor's. The SPI frame is out
	 * before this returns, so the caller may reboot. */
	const int radio = remappr_radio_unpair();

	if (radio != 0) {
		err = radio;
	}
#endif
	return err;
}

bool remappr_device_runtime_system_action(uint8_t action)
{
	if (action == REMAPPR_SYS_FACTORY_RESET) {
		const int err = remappr_device_runtime_factory_wipe();

		LOG_WRN("Factory reset (%d): rebooting", err);
		sys_reboot(SYS_REBOOT_COLD);
		return true;
	}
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
