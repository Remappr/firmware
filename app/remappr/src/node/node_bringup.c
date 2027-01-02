/*
 * Node bring-up (see node_bringup.h): the one order in which every node image
 * starts its USB device and its links.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>
#endif
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
#include <remappr/device_config.h> /* the control core */
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/config_blob.h>
#include <remappr/config_consumer.h>
#include <remappr/link_profile.h>
#endif
#endif
#if defined(CONFIG_REMAPPR_HID) || defined(CONFIG_REMAPPR_HID_AUX)
#include <remappr/hid.h>
#endif
#if !defined(CONFIG_REMAPPR_HID)
#include <remappr/usbd.h>
#endif
#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
#include <remappr/hid_gamepad.h>
#endif
#if defined(CONFIG_REMAPPR_HID_MOUSE)
#include <remappr/hid_mouse.h>
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter (N7) */
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_COORD)
#include <remappr/cluster_coord.h>
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
#include <remappr/cluster_fwd.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif

#include <remappr/board_caps.h>

#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif
#include "node_bringup.h"
#include "node_sinks.h"

LOG_MODULE_REGISTER(remappr_node_bringup, LOG_LEVEL_INF);

int node_usb_start(void)
{
	int err;

	/* The switched peripheral rail, before anything that may sit behind it. */
	node_ext_power_init();

	/* Every interface the devicetree declares registers before the shared USB
	 * device starts: one left out fails the whole device's init. */
#if defined(CONFIG_REMAPPR_CONTROL_USB)
	err = remappr_control_usb_init();
	if (err) {
		LOG_ERR("USB control init failed (%d)", err);
	}
#endif
#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
	err = remappr_hid_gamepad_register();
	if (err) {
		return err;
	}
#endif
#if defined(CONFIG_REMAPPR_HID)
	/* Registers the keyboard set and the pointer, then starts the device. */
	err = remappr_hid_init();
#else
#if defined(CONFIG_REMAPPR_HID_MOUSE)
	err = remappr_hid_mouse_register();
	if (err) {
		return err;
	}
#endif
#if defined(CONFIG_REMAPPR_HID_AUX)
	err = remappr_hid_aux_register();
	if (err) {
		return err;
	}
#endif
	err = remappr_usbd_start();
#endif
	return err;
}

int node_boot_hal(const struct node_engine_desc *engine)
{
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	node_engine_init(engine);
#else
	ARG_UNUSED(engine);
#endif
	int err = node_usb_start();

	if (err) {
		LOG_ERR("USB HID init failed (%d)", err);
	}
	return err;
}

const struct remappr_capabilities *node_boot_caps(void)
{
	static struct remappr_capabilities caps;

	caps.bits = remappr_caps_runtime();
	return &caps;
}

#if defined(CONFIG_REMAPPR_BLE) && defined(CONFIG_REMAPPR_DEVICE_CONFIG)
static int profile_cmd(bool select, uint8_t idx)
{
	return select ? remappr_ble_select_profile(idx) : remappr_ble_clear_profile(idx);
}

/* The §13 profile verbs, once BLE is up: only then does it own a profile
 * manager. A host switch over the control plane and one from a key drive the
 * same action sink. The manager races the BT RX callbacks; the glue's own
 * select/clear take its lock, so the control verbs go through them. */
static void profiles_wire(void)
{
	struct remappr_control *c = remappr_device_config_control();

	remappr_control_set_profiles(c, remappr_ble_profiles(), remappr_ble_apply_action, NULL);
	remappr_control_set_profile_cmd(c, profile_cmd);
}

/* Link speed plan S6: the link profile's BLE host mode. Not tied to the gaming
 * profile's wired-power rule. No config, no TBL_LINK_PROFILE or a rejected one =
 * battery (the decoder resets to it). */
static void ble_host_mode_apply(const uint8_t *buf, size_t len)
{
	struct remappr_link_profile p;
	bool present;

	remappr_link_profile_default(&p);
	if (buf != NULL) {
		(void)remappr_config_decode_link_profile(buf, len, &p, &present);
	}
	remappr_ble_set_host_fast(p.ble_host_mode == REMAPPR_BLE_HOST_MODE_FAST);
}

REMAPPR_CONFIG_CONSUMER_DEFINE(node_tbl_ble_mode, NULL, ble_host_mode_apply);
#else
static inline void profiles_wire(void)
{
}
#endif

void node_links_start(int (*bus_start)(void))
{
	int err;

#if defined(CONFIG_REMAPPR_HOST_LINK)
	/* Every sink first: a report rides the best link that is ready when it is
	 * sent, and a cluster member's input may arrive as soon as the bus is up. */
	remappr_host_link_register_builtins();
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (bus_start != NULL) {
		/* Above every local link while coordinated (§5.4). */
		remappr_cluster_uplink_register();
	}
#endif
#if defined(CONFIG_REMAPPR_BLE)
	/* Its control service is static: requests need nothing more. */
	err = remappr_ble_init();
	if (err) {
		LOG_ERR("BLE init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still reports. */
	} else {
		profiles_wire();
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still reports. */
	}
#endif
#if defined(CONFIG_REMAPPR_POWER)
	/* Idle clock: inputs keep it awake; after the timeouts the parts and the
	 * radio sleep (never on external power). */
	(void)remappr_power_svc_start();
#endif
	if (bus_start == NULL) {
		return;
	}
	err = bus_start();
	if (err) {
		LOG_ERR("node_bus init failed (%d); running alone", err);
		return;
	}
#if defined(CONFIG_REMAPPR_CLUSTER_COORD)
	/* In either role: a leaf follower simply never receives remote input. */
	remappr_coord_start();
#endif
}
