/*
 * Remappr control-plane host-bond persistence (architecture plan §19).
 *
 * A small TRUST SET of settings entries — "remappr/cauth/h<i>" (i in
 * 0..CONFIG_REMAPPR_CONTROL_AUTH_MAX_BONDS-1), each holding one bonded host's
 * 32-byte X25519 public key, plus "remappr/cauth/next", the ring cursor the
 * next addition writes at. The pure handshake (lib/control_auth) checks a
 * presented host key against ONE expected key (FINISH's expected_bond); the
 * FINISH glue consults bond_match() to decide which key that is, so any member
 * of the set can open a session. Additions past capacity overwrite the oldest
 * slot (insertion-order ring) — presence-authorized hosts are never refused.
 *
 * The pre-multi-bond layout ("remappr/cauth/host", one key) is migrated on the
 * first add: the legacy entry seeds slot 0 and is deleted, so an upgraded
 * device keeps its trusted host.
 *
 * At rest: the bonds are PUBLIC keys, so they need no confidentiality (unlike
 * the §17 radio LTKs, whose KMU/SAES wrap does not apply here). The threat that
 * matters is integrity — an attacker who can rewrite these entries via
 * flash/debug substitutes their own key and becomes an authorized host. That is
 * out of this layer's model; it is mitigated at the platform level by
 * debug-port lockdown (RDP/APPROTECT, §16), not by anything the store does.
 * Structure mirrors app/remappr/src/dongle/bonds.c (the radio-pipe bond store).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_control_auth_bond, LOG_LEVEL_INF);

#define BOND_KEY_PREFIX  "remappr/cauth"
#define BOND_LEGACY_LEAF "host"
#define BOND_LEGACY_KEY  BOND_KEY_PREFIX "/" BOND_LEGACY_LEAF
#define BOND_CURSOR_LEAF "next"
#define BOND_CURSOR_KEY  BOND_KEY_PREFIX "/" BOND_CURSOR_LEAF
#define BOND_BLOB_LEN    REMAPPR_CTRL_AUTH_PUBKEY_LEN
#define BOND_SLOTS       CONFIG_REMAPPR_CONTROL_AUTH_MAX_BONDS

/* Longest leaf is "h<i>" (i < 8 by Kconfig range) or the legacy/cursor names. */
#define BOND_LEAF_MAX 8

struct bond_set {
	uint8_t key[BOND_SLOTS][BOND_BLOB_LEN];
	bool used[BOND_SLOTS];
	uint8_t legacy[BOND_BLOB_LEN];
	bool legacy_used;
	uint8_t cursor; /* next slot an addition writes (ring) */
};

struct bond_load_ctx {
	struct bond_set *set;
};

static int bond_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	struct bond_load_ctx *ctx = param;
	uint8_t blob[BOND_BLOB_LEN];

	if (key == NULL) {
		return 0;
	}

	if (strcmp(key, BOND_CURSOR_LEAF) == 0) {
		uint8_t cur;

		if (len == sizeof(cur) &&
		    read_cb(cb_arg, &cur, sizeof(cur)) == (ssize_t)sizeof(cur)) {
			ctx->set->cursor = cur % BOND_SLOTS;
		}
		return 0;
	}

	int slot = -1;

	if (strcmp(key, BOND_LEGACY_LEAF) == 0) {
		slot = -2; /* legacy single-bond entry */
	} else if (key[0] == 'h' && key[1] >= '0' && key[1] <= '9' &&
		   key[2] == '\0') {
		slot = key[1] - '0';
		if (slot >= BOND_SLOTS) {
			return 0; /* slot beyond the compiled capacity: ignore */
		}
	} else {
		return 0;
	}

	if (len != sizeof(blob)) {
		LOG_WRN("Skipping host bond '%s': bad length %u", key,
			(unsigned)len);
		return 0;
	}
	if (read_cb(cb_arg, blob, sizeof(blob)) != (ssize_t)sizeof(blob)) {
		LOG_WRN("Host bond '%s' read failed", key);
		return 0;
	}

	if (slot == -2) {
		memcpy(ctx->set->legacy, blob, sizeof(blob));
		ctx->set->legacy_used = true;
	} else {
		memcpy(ctx->set->key[slot], blob, sizeof(blob));
		ctx->set->used[slot] = true;
	}
	return 0;
}

/* Load every stored bond (slots + legacy + cursor). @return 0 or negative. */
static int bond_set_load(struct bond_set *set)
{
	struct bond_load_ctx ctx = { .set = set };
	int err;

	memset(set, 0, sizeof(*set));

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
	return 0;
}

static bool bond_set_empty(const struct bond_set *set)
{
	if (set->legacy_used) {
		return false;
	}
	for (int i = 0; i < BOND_SLOTS; i++) {
		if (set->used[i]) {
			return false;
		}
	}
	return true;
}

static bool bond_set_has(const struct bond_set *set,
			 const uint8_t pub[BOND_BLOB_LEN])
{
	if (set->legacy_used &&
	    memcmp(set->legacy, pub, BOND_BLOB_LEN) == 0) {
		return true;
	}
	for (int i = 0; i < BOND_SLOTS; i++) {
		if (set->used[i] &&
		    memcmp(set->key[i], pub, BOND_BLOB_LEN) == 0) {
			return true;
		}
	}
	return false;
}

static int bond_slot_save(int slot, const uint8_t pub[BOND_BLOB_LEN])
{
	char name[sizeof(BOND_KEY_PREFIX) + BOND_LEAF_MAX];

	(void)snprintf(name, sizeof(name), BOND_KEY_PREFIX "/h%d", slot);
	return settings_save_one(name, pub, BOND_BLOB_LEN);
}

static int bond_cursor_save(uint8_t cursor)
{
	return settings_save_one(BOND_CURSOR_KEY, &cursor, sizeof(cursor));
}

int remappr_control_auth_bond_load(uint8_t out[REMAPPR_CTRL_AUTH_PUBKEY_LEN])
{
	struct bond_set set;
	int err;

	if (out == NULL) {
		return -EINVAL;
	}

	err = bond_set_load(&set);
	if (err) {
		return err;
	}

	if (set.legacy_used) {
		memcpy(out, set.legacy, BOND_BLOB_LEN);
		return 1;
	}
	for (int i = 0; i < BOND_SLOTS; i++) {
		if (set.used[i]) {
			memcpy(out, set.key[i], BOND_BLOB_LEN);
			return 1;
		}
	}
	return 0;
}

int remappr_control_auth_bond_match(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN])
{
	struct bond_set set;
	int err;

	if (host_pub == NULL) {
		return -EINVAL;
	}

	err = bond_set_load(&set);
	if (err) {
		return err;
	}

	if (bond_set_empty(&set)) {
		return 0;
	}
	return bond_set_has(&set, host_pub) ? 1 : -ENOENT;
}

int remappr_control_auth_bond_add(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN])
{
	struct bond_set set;
	int err;

	if (host_pub == NULL) {
		return -EINVAL;
	}

	err = bond_set_load(&set);
	if (err) {
		return err;
	}

	if (bond_set_has(&set, host_pub)) {
		return 0; /* already trusted */
	}

	/* One-time migration: the legacy single-bond entry seeds slot 0 so an
	 * upgraded device keeps its trusted host, then the old entry goes away. */
	if (set.legacy_used) {
		err = bond_slot_save(0, set.legacy);
		if (err) {
			return err;
		}
		(void)settings_delete(BOND_LEGACY_KEY);
		set.used[0] = true;
		memcpy(set.key[0], set.legacy, BOND_BLOB_LEN);
		set.legacy_used = false;
		if (set.cursor == 0) {
			set.cursor = 1 % BOND_SLOTS;
		}
	}

	/* Prefer a free slot; when full, the ring cursor points at the oldest. */
	int slot = -1;

	for (int i = 0; i < BOND_SLOTS; i++) {
		int cand = (set.cursor + i) % BOND_SLOTS;

		if (!set.used[cand]) {
			slot = cand;
			break;
		}
	}
	if (slot < 0) {
		slot = set.cursor;
		LOG_WRN("Host-bond slots full; evicting oldest (slot %d)", slot);
	}

	err = bond_slot_save(slot, host_pub);
	if (err) {
		return err;
	}
	return bond_cursor_save((uint8_t)((slot + 1) % BOND_SLOTS));
}

int remappr_control_auth_bond_store(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN])
{
	int err;

	if (host_pub == NULL) {
		return -EINVAL;
	}

	err = remappr_control_auth_bond_clear();
	if (err) {
		return err;
	}
	return remappr_control_auth_bond_add(host_pub);
}

int remappr_control_auth_bond_clear(void)
{
	char name[sizeof(BOND_KEY_PREFIX) + BOND_LEAF_MAX];
	int err;

	err = settings_subsys_init();
	if (err) {
		LOG_ERR("Settings init failed (%d)", err);
		return err;
	}

	for (int i = 0; i < BOND_SLOTS; i++) {
		(void)snprintf(name, sizeof(name), BOND_KEY_PREFIX "/h%d", i);
		err = settings_delete(name);
		if (err) {
			return err;
		}
	}
	(void)settings_delete(BOND_CURSOR_KEY);
	return settings_delete(BOND_LEGACY_KEY);
}
