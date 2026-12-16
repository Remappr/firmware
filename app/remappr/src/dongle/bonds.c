/*
 * Remappr dongle bond persistence (architecture plan §17, M7.3b).
 *
 * One settings entry per bonded pipe — "remappr/bond/<pipe>" holding the
 * BOND_BLOB_LEN record below (device_type, LTK, short_id, device_id,
 * node_role). Plain NVS for the M7.3b bring-up dongle; KMU/SAES key wrapping
 * is product-silicon glue (§17), not the nRF52840 devkit's. Every stack copy
 * of a blob is zeroized after use (it carries the LTK).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "bonds.h"

#include <remappr/crypto_core.h>

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_dongle_bonds, CONFIG_REMAPPR_DONGLE_LOG_LEVEL);

#define BOND_KEY_PREFIX "remappr/bond"
/* "remappr/nuid/<pipe>": the node's 8-byte UID, apart from the bond so the
 * LTK-carrying blob and its back-compat forms stay as they are. */
#define UID_KEY_PREFIX "remappr/nuid"
/* [device_type u8 | LTK 16 B | short_id u16 LE | device_id 6 B | node_role u8] —
 * short_id is the RUCP §6 relay address, device_id the stable node identity for
 * re-pair pipe reuse, node_role the §5 election-role low byte (which node is the
 * master) so it survives a reboot-warm resume that never re-pairs. */
#define BOND_BLOB_LEN   (1U + REMAPPR_RADIO_LTK_LEN + 2U + REMAPPR_PAIR_DEVICE_ID_LEN + 1U)
/* Back-compat lengths accepted on load (missing fields default to 0):
 *   _V3     pre-node_role blob (device_id present, no role)
 *   _V2     pre-device-id blob (short_id present, no device_id)
 *   _LEGACY pre-RUCP blob (neither short_id nor device_id) */
#define BOND_BLOB_LEN_V3     (1U + REMAPPR_RADIO_LTK_LEN + 2U + REMAPPR_PAIR_DEVICE_ID_LEN)
#define BOND_BLOB_LEN_V2     (1U + REMAPPR_RADIO_LTK_LEN + 2U)
#define BOND_BLOB_LEN_LEGACY (1U + REMAPPR_RADIO_LTK_LEN)

struct bonds_load_ctx {
	struct remappr_hub_bond *out;
	size_t cap;
	size_t count;
};

static int bond_load_cb(const char *key, size_t len,
			settings_read_cb read_cb, void *cb_arg, void *param)
{
	struct bonds_load_ctx *ctx = param;
	uint8_t blob[BOND_BLOB_LEN];

	/* key is the part after "remappr/bond/": a single pipe digit. */
	if (key == NULL || key[0] < '1' || key[0] > '7' || key[1] != '\0') {
		LOG_WRN("Skipping malformed bond key");
		return 0;
	}
	/* Accept the current 26-byte blob plus the three shorter back-compat forms. */
	if (len != BOND_BLOB_LEN && len != BOND_BLOB_LEN_V3 &&
	    len != BOND_BLOB_LEN_V2 && len != BOND_BLOB_LEN_LEGACY) {
		LOG_WRN("Skipping bond %c: bad length %u", key[0], (unsigned)len);
		return 0;
	}
	if (ctx->count >= ctx->cap) {
		return 0;
	}
	if (read_cb(cb_arg, blob, len) != (ssize_t)len) {
		LOG_WRN("Skipping bond %c: read failed", key[0]);
		remappr_crypto_zeroize(blob, sizeof(blob));
		return 0;
	}

	struct remappr_hub_bond *b = &ctx->out[ctx->count];

	/* The caller's array is not cleared: the UID fields stay unknown until
	 * uid_load_cb finds one for this pipe. */
	*b = (struct remappr_hub_bond){0};
	b->pipe = (uint8_t)(key[0] - '0');
	b->device_type = blob[0];
	memcpy(b->ltk, &blob[1], REMAPPR_RADIO_LTK_LEN);
	/* short_id present from V2 on; legacy blob predates it. */
	b->short_id = (len >= BOND_BLOB_LEN_V2)
			      ? sys_get_le16(&blob[1U + REMAPPR_RADIO_LTK_LEN])
			      : 0U;
	/* device_id present from V3 on; zero it otherwise so a stale stack value can
	 * never produce a false re-pair match. */
	if (len >= BOND_BLOB_LEN_V3) {
		memcpy(b->device_id, &blob[1U + REMAPPR_RADIO_LTK_LEN + 2U],
		       REMAPPR_PAIR_DEVICE_ID_LEN);
	} else {
		memset(b->device_id, 0, REMAPPR_PAIR_DEVICE_ID_LEN);
	}
	/* node_role present only in the current blob; 0 = unknown (no master) otherwise. */
	b->node_role = (len == BOND_BLOB_LEN)
			       ? blob[1U + REMAPPR_RADIO_LTK_LEN + 2U +
				      REMAPPR_PAIR_DEVICE_ID_LEN]
			       : 0U;
	ctx->count++;
	remappr_crypto_zeroize(blob, sizeof(blob)); /* held the LTK */
	return 0;
}

/* A stored node UID: fill the loaded bond of the same pipe. */
static int uid_load_cb(const char *key, size_t len, settings_read_cb read_cb,
		       void *cb_arg, void *param)
{
	struct bonds_load_ctx *ctx = param;

	if (key == NULL || key[0] < '1' || key[0] > '7' || key[1] != '\0' ||
	    len != REMAPPR_NODE_UID_LEN) {
		return 0;
	}
	for (size_t i = 0; i < ctx->count; i++) {
		struct remappr_hub_bond *b = &ctx->out[i];

		if (b->pipe == (uint8_t)(key[0] - '0')) {
			b->uid_known = read_cb(cb_arg, b->uid, len) == (ssize_t)len;
		}
	}
	return 0;
}

int remappr_dongle_bonds_load(struct remappr_hub_bond *out, size_t cap)
{
	struct bonds_load_ctx ctx = { .out = out, .cap = cap };
	int err;

	err = settings_subsys_init();
	if (err) {
		LOG_ERR("Settings init failed (%d)", err);
		return err;
	}

	err = settings_load_subtree_direct(BOND_KEY_PREFIX, bond_load_cb, &ctx);
	if (err) {
		LOG_ERR("Bond load failed (%d)", err);
		return err;
	}

	/* After the bonds: a UID only counts for a pipe that is bonded. */
	err = settings_load_subtree_direct(UID_KEY_PREFIX, uid_load_cb, &ctx);
	if (err) {
		LOG_WRN("Node UID load failed (%d)", err); /* re-read from the nodes */
	}

	LOG_INF("Loaded %u bond(s)", (unsigned)ctx.count);
	return (int)ctx.count;
}

static void bond_key(char *buf, size_t cap, uint8_t pipe)
{
	(void)snprintf(buf, cap, BOND_KEY_PREFIX "/%u", pipe);
}

int remappr_dongle_bonds_store(const struct remappr_hub_bond *bond)
{
	uint8_t blob[BOND_BLOB_LEN];
	char key[sizeof(BOND_KEY_PREFIX) + 4];

	blob[0] = bond->device_type;
	memcpy(&blob[1], bond->ltk, REMAPPR_RADIO_LTK_LEN);
	sys_put_le16(bond->short_id, &blob[1U + REMAPPR_RADIO_LTK_LEN]);
	memcpy(&blob[1U + REMAPPR_RADIO_LTK_LEN + 2U], bond->device_id,
	       REMAPPR_PAIR_DEVICE_ID_LEN);
	blob[1U + REMAPPR_RADIO_LTK_LEN + 2U + REMAPPR_PAIR_DEVICE_ID_LEN] =
		bond->node_role;
	bond_key(key, sizeof(key), bond->pipe);

	int err = settings_save_one(key, blob, sizeof(blob));

	remappr_crypto_zeroize(blob, sizeof(blob)); /* held the LTK */
	return err;
}

int remappr_dongle_bonds_store_uid(uint8_t pipe, const uint8_t uid[REMAPPR_NODE_UID_LEN])
{
	char key[sizeof(UID_KEY_PREFIX) + 4];

	(void)snprintf(key, sizeof(key), UID_KEY_PREFIX "/%u", pipe);
	return settings_save_one(key, uid, REMAPPR_NODE_UID_LEN);
}

int remappr_dongle_bonds_delete_uid(uint8_t pipe)
{
	char key[sizeof(UID_KEY_PREFIX) + 4];

	(void)snprintf(key, sizeof(key), UID_KEY_PREFIX "/%u", pipe);
	return settings_delete(key);
}

int remappr_dongle_bonds_delete(uint8_t pipe)
{
	char key[sizeof(BOND_KEY_PREFIX) + 4];

	(void)remappr_dongle_bonds_delete_uid(pipe);
	bond_key(key, sizeof(key), pipe);
	return settings_delete(key);
}
