/*
 * Device-made cluster key (device JSON v2 F7, node.security.clusterKey "device").
 *
 * The coordinator makes the 16-byte cluster PSK with the PSA RNG at its first
 * member and keeps it in settings with an epoch. It sends it to each joined
 * child over a SEALED port only (the link encrypts and authenticates every
 * frame: ESB peer, BLE peer), unicast and never forwarded; a child stores it and
 * passes it on to its own sealed children. The key never reaches a config blob,
 * a host read or a cleartext wire. A USART member gets none until part 3 (a
 * sealed transfer over the wired bus).
 *
 * Every call runs on the node_bus thread (roster hooks, RX dispatch), or at
 * init before that thread starts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <zephyr/sys/byteorder.h>
#include <remappr/config_blob.h> /* REMAPPR_CLUSTER_PSK_LEN */
#include <remappr/crypto_core.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto_msg.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#define CKEY_SETTINGS "remappr/cluster/key"

BUILD_ASSERT(REMAPPR_CLUSTER_KEY_WIRE == 4U + REMAPPR_CLUSTER_PSK_LEN);

/* u32 epoch (LE) then the key: the settings record is the wire payload. */
static uint8_t ckey[REMAPPR_CLUSTER_KEY_WIRE];
static bool ckey_held;

static int ckey_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(ckey) &&
	    read_cb(cb_arg, ckey, sizeof(ckey)) == (ssize_t)sizeof(ckey)) {
		ckey_held = true;
	}
	return 0;
}

/* Hold @p rec (epoch + key): RAM, the node-bus MAC key, then flash. */
static void ckey_adopt(const uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE])
{
	memcpy(ckey, rec, sizeof(ckey));
	ckey_held = true;
	(void)remappr_node_bus_set_cluster_psk(&ckey[4], REMAPPR_CLUSTER_PSK_LEN);
	int rc = settings_save_one(CKEY_SETTINGS, ckey, sizeof(ckey));

	if (rc != 0) {
		LOG_WRN("cluster key not stored (%d); held until reboot", rc);
	}
}

void nb_ckey_init(void)
{
	(void)settings_subsys_init();
	(void)settings_load_subtree_direct(CKEY_SETTINGS, ckey_load_cb, NULL);
	if (ckey_held) {
		(void)remappr_node_bus_set_cluster_psk(&ckey[4], REMAPPR_CLUSTER_PSK_LEN);
		LOG_INF("cluster key epoch %u", sys_get_le32(ckey));
	}
}

void nb_ckey_mint_if_none(void)
{
	uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE];

	if (ckey_held || !nb_role_is_main()) {
		return;
	}
	sys_put_le32(1U, rec);
	if (remappr_crypto_random(&rec[4], REMAPPR_CLUSTER_PSK_LEN) != 0) {
		LOG_ERR("cluster key: no RNG; the cluster stays unauthenticated");
		return; /* never a predictable key */
	}
	ckey_adopt(rec);
	remappr_crypto_zeroize(rec, sizeof(rec));
	LOG_INF("cluster key made (epoch 1)");
}

/* The key to every joined child on a sealed downstream port. */
static void ckey_send_down(void)
{
	for (size_t i = 0; i < NB_PORT_COUNT; i++) {
		struct nb_port *p = &nb_ports[i];

		if (p->dir != NB_DOWNSTREAM || p->link == NULL || !p->link->sealed ||
		    p->join.state != REMAPPR_JOIN_READY) {
			continue;
		}
		(void)nb_send_control(p, REMAPPR_PKT_CLUSTER_KEY, p->join.short_id,
				      ckey, sizeof(ckey));
	}
}

void nb_ckey_send_all(void)
{
	if (ckey_held && nb_role_is_main()) {
		ckey_send_down();
	}
}

void nb_ckey_on_xfer(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	/* Only from our parent, and only on a link that sealed the frame: a
	 * cleartext port must never be a way to set (or learn) the key. */
	if (len != REMAPPR_CLUSTER_KEY_WIRE || p->dir != NB_UPSTREAM || p->link == NULL ||
	    !p->link->sealed) {
		return;
	}
	if (ckey_held && memcmp(ckey, payload, sizeof(ckey)) == 0) {
		return; /* already ours: every roster change re-offers it */
	}
	ckey_adopt(payload);
	LOG_INF("cluster key epoch %u from parent", sys_get_le32(ckey));
	ckey_send_down(); /* a relay passes it to its own sealed children */
}
