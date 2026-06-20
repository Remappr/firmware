/*
 * Remappr control-plane host-bond persistence (architecture plan §19).
 *
 * One settings entry — "remappr/cauth/host" holding the bonded host's 32-byte
 * X25519 public key. The pure handshake (lib/control_auth) checks a presented
 * host key against this bond (FINISH's expected_bond) so a session survives a
 * reboot; this is the Zephyr/settings glue that pure layer deliberately omits.
 * One trusted host (the config tool); a new bind replaces the old.
 *
 * At rest: the bond is a PUBLIC key, so it needs no confidentiality (unlike the
 * §17 radio LTKs, whose KMU/SAES wrap does not apply here). The threat that
 * matters is integrity — an attacker who can rewrite this entry via flash/debug
 * substitutes their own key and becomes the authorized host. That is out of
 * this layer's model; it is mitigated at the platform level by debug-port
 * lockdown (RDP/APPROTECT, §16), not by anything the store does. Structure
 * mirrors app/dongle/src/bonds.c (the radio-pipe bond store).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/control_auth.h>

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(remappr_control_auth_bond, LOG_LEVEL_INF);

#define BOND_KEY_PREFIX "remappr/cauth"
#define BOND_KEY_LEAF   "host"
#define BOND_KEY        BOND_KEY_PREFIX "/" BOND_KEY_LEAF
#define BOND_BLOB_LEN   REMAPPR_CTRL_AUTH_PUBKEY_LEN

struct bond_load_ctx {
	uint8_t *out;
	bool found;
};

static int bond_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	struct bond_load_ctx *ctx = param;
	uint8_t blob[BOND_BLOB_LEN];

	/* key is the part below "remappr/cauth": expect exactly the leaf "host". */
	if (key == NULL || strcmp(key, BOND_KEY_LEAF) != 0) {
		return 0;
	}
	if (len != sizeof(blob)) {
		LOG_WRN("Skipping host bond: bad length %u", (unsigned)len);
		return 0;
	}
	if (read_cb(cb_arg, blob, sizeof(blob)) != (ssize_t)sizeof(blob)) {
		LOG_WRN("Host bond read failed");
		return 0;
	}

	memcpy(ctx->out, blob, sizeof(blob));
	ctx->found = true;
	return 0;
}

int remappr_control_auth_bond_load(uint8_t out[REMAPPR_CTRL_AUTH_PUBKEY_LEN])
{
	struct bond_load_ctx ctx = { .out = out, .found = false };
	int err;

	if (out == NULL) {
		return -EINVAL;
	}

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

	return ctx.found ? 1 : 0;
}

int remappr_control_auth_bond_store(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN])
{
	int err;

	if (host_pub == NULL) {
		return -EINVAL;
	}

	err = settings_subsys_init();
	if (err) {
		LOG_ERR("Settings init failed (%d)", err);
		return err;
	}

	return settings_save_one(BOND_KEY, host_pub, BOND_BLOB_LEN);
}

int remappr_control_auth_bond_clear(void)
{
	int err;

	err = settings_subsys_init();
	if (err) {
		LOG_ERR("Settings init failed (%d)", err);
		return err;
	}

	return settings_delete(BOND_KEY);
}
