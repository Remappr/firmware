/*
 * Persistent control-host bond store tests (§19, Phase I glue slice 2). Drives
 * the settings/NVS-backed bond store (subsys/remappr/control_auth/bond_store.c)
 * through store/load/clear round-trips, then the slice's reason to exist: a
 * loaded bond fed to remappr_control_auth_finish() as expected_bond gates a
 * presented host key exactly like the pure unit tests' in-RAM bond. NVS is
 * backed by the native_sim flash simulator; a per-test clear isolates cases.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>
#include <remappr/crypto_core.h>

#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>
#include <errno.h>
#include <string.h>

#define PK REMAPPR_CTRL_AUTH_PUBKEY_LEN

/* A recognisable, non-trivial 32-byte key pattern. */
static void fill_key(uint8_t k[PK], uint8_t seed)
{
	for (size_t i = 0; i < PK; i++) {
		k[i] = (uint8_t)(seed + i * 7U);
	}
}

/* Clear before each case so NVS state never leaks between tests. */
static void bond_before(void *f)
{
	ARG_UNUSED(f);
	(void)remappr_control_auth_bond_clear();
}

/* ---- store / load / clear round-trips -------------------------------- */

ZTEST(control_auth_bond, test_load_empty_returns_zero)
{
	uint8_t out[PK];

	memset(out, 0xEE, sizeof(out));
	zassert_equal(remappr_control_auth_bond_load(out), 0,
		      "no bond stored -> 0");
	/* out must be left untouched when nothing is loaded. */
	for (size_t i = 0; i < PK; i++) {
		zassert_equal(out[i], 0xEE, "out clobbered on empty load");
	}
}

ZTEST(control_auth_bond, test_store_then_load_roundtrip)
{
	uint8_t key[PK];
	uint8_t out[PK];

	fill_key(key, 0x10);
	zassert_equal(remappr_control_auth_bond_store(key), 0, "store");

	memset(out, 0, sizeof(out));
	zassert_equal(remappr_control_auth_bond_load(out), 1, "bond present");
	zassert_mem_equal(out, key, PK, "loaded bond must match stored");
}

ZTEST(control_auth_bond, test_store_overwrites_prior_bond)
{
	uint8_t k1[PK];
	uint8_t k2[PK];
	uint8_t out[PK];

	fill_key(k1, 0x01);
	fill_key(k2, 0x80);

	zassert_equal(remappr_control_auth_bond_store(k1), 0, "store k1");
	zassert_equal(remappr_control_auth_bond_store(k2), 0, "rebind k2");

	zassert_equal(remappr_control_auth_bond_load(out), 1, "bond present");
	zassert_mem_equal(out, k2, PK, "rebind must replace the old bond");
}

ZTEST(control_auth_bond, test_clear_removes_bond)
{
	uint8_t key[PK];
	uint8_t out[PK];

	fill_key(key, 0x33);
	zassert_equal(remappr_control_auth_bond_store(key), 0, "store");
	zassert_equal(remappr_control_auth_bond_load(out), 1, "present");

	zassert_equal(remappr_control_auth_bond_clear(), 0, "clear");
	zassert_equal(remappr_control_auth_bond_load(out), 0, "gone after clear");
}

ZTEST(control_auth_bond, test_clear_when_empty_is_ok)
{
	/* bond_before already cleared; clearing an absent bond is success. */
	zassert_equal(remappr_control_auth_bond_clear(), 0, "clear-empty is ok");
}

ZTEST(control_auth_bond, test_null_args_rejected)
{
	zassert_true(remappr_control_auth_bond_load(NULL) < 0, "load(NULL)");
	zassert_true(remappr_control_auth_bond_store(NULL) < 0, "store(NULL)");
}

/* ---- the point of the slice: a loaded bond gates FINISH -------------- */

ZTEST(control_auth_bond, test_loaded_bond_feeds_finish)
{
	psa_key_id_t host_id = PSA_KEY_ID_NULL;
	uint8_t host_pub[PK];
	uint8_t bond[PK];
	uint8_t dev_pub[PK];
	struct remappr_control_auth dev = {0};

	/* A real host identity so FINISH's ECDH over the bonded key succeeds. */
	zassert_equal(remappr_crypto_init(), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_gen_x25519(&host_id), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_export_x25519_public(host_id, host_pub),
		      REMAPPR_CRYPTO_OK);

	/* Persist it, then load it back as the device would at boot. */
	zassert_equal(remappr_control_auth_bond_store(host_pub), 0, "store");
	zassert_equal(remappr_control_auth_bond_load(bond), 1, "load");
	zassert_mem_equal(bond, host_pub, PK, "loaded bond bytes exact");

	/* Right key against the loaded bond -> session established. */
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	zassert_equal(remappr_control_auth_finish(&dev, host_pub, bond),
		      REMAPPR_CTRL_AUTH_OK, "matching key + loaded bond -> OK");
	zassert_true(remappr_control_auth_established(&dev));

	/* Wrong presented key against the same loaded bond -> EAUTH. */
	uint8_t wrong[PK];

	memcpy(wrong, host_pub, PK);
	wrong[0] ^= 0xFF;
	remappr_control_auth_reset(&dev);
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	zassert_equal(remappr_control_auth_finish(&dev, wrong, bond),
		      REMAPPR_CTRL_AUTH_EAUTH, "impostor key vs loaded bond -> EAUTH");
	zassert_false(remappr_control_auth_established(&dev));

	remappr_control_auth_reset(&dev);
	remappr_crypto_destroy_key(host_id);
}

/* ---- defensive load-path guards (corruption / near-miss keys) -------- */

ZTEST(control_auth_bond, test_wrong_length_record_skipped)
{
	uint8_t shortblob[PK - 1];
	uint8_t out[PK];

	/* A truncated/corrupt record under the real key must NOT load as a key:
	 * the loader fails closed (returns 0) and leaves the caller buffer alone. */
	memset(shortblob, 0xA5, sizeof(shortblob));
	zassert_equal(settings_subsys_init(), 0, "settings init");
	zassert_equal(settings_save_one("remappr/cauth/host", shortblob,
					sizeof(shortblob)), 0, "plant bad record");

	memset(out, 0xEE, sizeof(out));
	zassert_equal(remappr_control_auth_bond_load(out), 0,
		      "wrong-length record reads as no-bond");
	for (size_t i = 0; i < PK; i++) {
		zassert_equal(out[i], 0xEE, "out clobbered by bad record");
	}
}

ZTEST(control_auth_bond, test_wrong_leaf_key_skipped)
{
	uint8_t key[PK];
	uint8_t out[PK];

	/* A sibling key under the prefix is not the bond and must be ignored by
	 * the leaf-name filter. */
	fill_key(key, 0x44);
	zassert_equal(settings_subsys_init(), 0, "settings init");
	zassert_equal(settings_save_one("remappr/cauth/other", key, PK), 0,
		      "plant sibling key");

	memset(out, 0xEE, sizeof(out));
	zassert_equal(remappr_control_auth_bond_load(out), 0,
		      "non-'host' leaf must not load as the bond");

	/* Don't leave the sibling behind for later cases (bond_before only clears
	 * the canonical "host" leaf). */
	zassert_equal(settings_delete("remappr/cauth/other"), 0, "cleanup sibling");
}

ZTEST(control_auth_bond, test_rebind_after_clear)
{
	uint8_t k1[PK];
	uint8_t k2[PK];
	uint8_t out[PK];

	/* store -> clear -> store exercises the NVS delete-then-rewrite path
	 * (distinct from the in-place overwrite above) — the unbind/rebind cycle. */
	fill_key(k1, 0x05);
	fill_key(k2, 0x90);

	zassert_equal(remappr_control_auth_bond_store(k1), 0, "store k1");
	zassert_equal(remappr_control_auth_bond_clear(), 0, "unbind");
	zassert_equal(remappr_control_auth_bond_load(out), 0, "cleared");

	zassert_equal(remappr_control_auth_bond_store(k2), 0, "rebind k2");
	zassert_equal(remappr_control_auth_bond_load(out), 1, "rebind present");
	zassert_mem_equal(out, k2, PK, "rebind loads the new key");
}

/* ---- the bootstrap the glue exists for: capture -> persist -> reload -> gate */

ZTEST(control_auth_bond, test_first_contact_bootstrap_loop)
{
	psa_key_id_t host_id = PSA_KEY_ID_NULL;
	uint8_t host_pub[PK];
	uint8_t dev_pub[PK];
	uint8_t bond[PK];
	uint8_t wrong[PK];
	struct remappr_control_auth dev = {0};
	const uint8_t *peer;

	zassert_equal(remappr_crypto_init(), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_gen_x25519(&host_id), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_export_x25519_public(host_id, host_pub),
		      REMAPPR_CRYPTO_OK);

	/* Factory-fresh: no bond. */
	zassert_equal(remappr_control_auth_bond_load(bond), 0, "factory: no bond");

	/* First contact: a presence-gated FINISH binds TOFU (expected_bond=NULL),
	 * then the device persists exactly what peer_pub() captured. */
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	zassert_equal(remappr_control_auth_finish(&dev, host_pub, NULL),
		      REMAPPR_CTRL_AUTH_OK, "first-contact bind");
	peer = remappr_control_auth_peer_pub(&dev);
	zassert_not_null(peer, "peer pub after finish");
	zassert_equal(remappr_control_auth_bond_store(peer), 0, "persist peer key");

	/* Reboot analogue: reload the persisted bond and gate a new session. */
	zassert_equal(remappr_control_auth_bond_load(bond), 1, "bond persisted");
	zassert_mem_equal(bond, host_pub, PK, "persisted == captured peer key");

	remappr_control_auth_reset(&dev);
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	zassert_equal(remappr_control_auth_finish(&dev, host_pub, bond),
		      REMAPPR_CTRL_AUTH_OK, "returning host gates against the bond");

	/* An impostor presenting a different key against the same bond is rejected. */
	memcpy(wrong, host_pub, PK);
	wrong[0] ^= 0xFF;
	remappr_control_auth_reset(&dev);
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	zassert_equal(remappr_control_auth_finish(&dev, wrong, bond),
		      REMAPPR_CTRL_AUTH_EAUTH, "impostor rejected after bootstrap");

	remappr_control_auth_reset(&dev);
	remappr_crypto_destroy_key(host_id);
}

/* ---- multi-bond trust set (§19): match / add / evict / migrate -------- */

ZTEST(control_auth_bond, test_match_semantics)
{
	uint8_t k1[PK];
	uint8_t k2[PK];

	fill_key(k1, 0x21);
	fill_key(k2, 0x42);

	/* Empty store: 0 (factory fresh), regardless of the key asked about. */
	zassert_equal(remappr_control_auth_bond_match(k1), 0, "empty -> 0");

	zassert_equal(remappr_control_auth_bond_add(k1), 0, "add k1");
	zassert_equal(remappr_control_auth_bond_match(k1), 1, "member -> 1");
	zassert_equal(remappr_control_auth_bond_match(k2), -ENOENT,
		      "non-member with bonds present -> -ENOENT");
	zassert_true(remappr_control_auth_bond_match(NULL) < 0, "match(NULL)");
}

ZTEST(control_auth_bond, test_add_is_idempotent_and_coexists)
{
	uint8_t k1[PK];
	uint8_t k2[PK];
	uint8_t k3[PK];

	fill_key(k1, 0x11);
	fill_key(k2, 0x22);
	fill_key(k3, 0x33);

	/* Three distinct hosts (app, browser, CLI) all become members. */
	zassert_equal(remappr_control_auth_bond_add(k1), 0, "add k1");
	zassert_equal(remappr_control_auth_bond_add(k2), 0, "add k2");
	zassert_equal(remappr_control_auth_bond_add(k3), 0, "add k3");
	zassert_equal(remappr_control_auth_bond_add(k2), 0, "re-add k2 (idempotent)");

	zassert_equal(remappr_control_auth_bond_match(k1), 1, "k1 member");
	zassert_equal(remappr_control_auth_bond_match(k2), 1, "k2 member");
	zassert_equal(remappr_control_auth_bond_match(k3), 1, "k3 member");

	/* Clear wipes the whole set. */
	zassert_equal(remappr_control_auth_bond_clear(), 0, "clear all");
	zassert_equal(remappr_control_auth_bond_match(k1), 0, "k1 gone");
	zassert_equal(remappr_control_auth_bond_match(k3), 0, "k3 gone");
}

ZTEST(control_auth_bond, test_capacity_evicts_oldest)
{
	uint8_t k[CONFIG_REMAPPR_CONTROL_AUTH_MAX_BONDS + 1][PK];

	for (int i = 0; i <= CONFIG_REMAPPR_CONTROL_AUTH_MAX_BONDS; i++) {
		fill_key(k[i], (uint8_t)(0x50 + i));
		zassert_equal(remappr_control_auth_bond_add(k[i]), 0, "add");
	}

	/* One past capacity: the OLDEST (k[0]) was evicted, everyone else stays. */
	zassert_equal(remappr_control_auth_bond_match(k[0]), -ENOENT,
		      "oldest evicted at capacity");
	for (int i = 1; i <= CONFIG_REMAPPR_CONTROL_AUTH_MAX_BONDS; i++) {
		zassert_equal(remappr_control_auth_bond_match(k[i]), 1,
			      "newer bonds survive");
	}
}

ZTEST(control_auth_bond, test_legacy_single_bond_migrates)
{
	uint8_t legacy[PK];
	uint8_t fresh[PK];
	uint8_t out[PK];

	fill_key(legacy, 0x77);
	fill_key(fresh, 0x99);

	/* A pre-multi-bond device: one key under the legacy leaf. */
	zassert_equal(settings_subsys_init(), 0, "settings init");
	zassert_equal(settings_save_one("remappr/cauth/host", legacy, PK), 0,
		      "plant legacy bond");

	/* The legacy bond is already a member (no migration needed to match). */
	zassert_equal(remappr_control_auth_bond_match(legacy), 1, "legacy member");
	zassert_equal(remappr_control_auth_bond_load(out), 1, "legacy loads");
	zassert_mem_equal(out, legacy, PK, "legacy bytes exact");

	/* Adding a second host migrates the legacy entry into a slot: BOTH keys
	 * are members afterwards — the upgrade must not orphan the old host. */
	zassert_equal(remappr_control_auth_bond_add(fresh), 0, "add fresh");
	zassert_equal(remappr_control_auth_bond_match(legacy), 1,
		      "legacy survives migration");
	zassert_equal(remappr_control_auth_bond_match(fresh), 1, "fresh member");
}

ZTEST_SUITE(control_auth_bond, NULL, NULL, bond_before, NULL, NULL);
