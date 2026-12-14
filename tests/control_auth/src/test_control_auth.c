/*
 * Control-plane auth unit tests (§19). The test plays the HOST (static identity
 * key, initiator) and drives the device-side state machine through a full
 * ephemeral-static handshake + AEAD command round-trip, then the attack cases:
 * bond mismatch, possession failure (right bond, wrong private key), tamper,
 * replay, and out-of-order calls. PSA-backed on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>
#include <remappr/crypto_core.h>
#include <zephyr/ztest.h>
#include <string.h>

/* MUST match CA_INFO_SESSION in lib/control_auth/control_auth.c — the round-trip
 * tests fail loudly if these drift. */
#define HOST_INFO_SESSION "remappr-ctrl-auth session v1"
#define PK 32U
#define TAG 16U
#define NONCE 13U

/* A host identity: a static X25519 keypair, plus the derived session key once
 * the device's ephemeral public key is known. */
struct host {
	psa_key_id_t id;       /* static identity private key */
	uint8_t pub[PK];
	psa_key_id_t session;  /* AES-128-CCM session key */
	uint32_t tx;           /* host -> device counter */
};

static void host_make(struct host *h)
{
	memset(h, 0, sizeof(*h));
	zassert_equal(remappr_crypto_init(), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_gen_x25519(&h->id), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_export_x25519_public(h->id, h->pub),
		      REMAPPR_CRYPTO_OK);
}

/* Derive the session key the same way the device does: ECDH(host_id, dev_pub)
 * over salt = dev_pub || host_pub. @p id is whichever private key the caller
 * wants to prove possession of (the real identity, or an attacker's). */
static void host_derive(struct host *h, psa_key_id_t id, const uint8_t dev_pub[PK])
{
	uint8_t salt[2 * PK];
	uint8_t raw[16];

	memcpy(&salt[0], dev_pub, PK);
	memcpy(&salt[PK], h->pub, PK);
	zassert_equal(remappr_crypto_ecdh_hkdf(id, dev_pub, salt, sizeof(salt),
					       HOST_INFO_SESSION, raw,
					       sizeof(raw)),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_import_aes128_ccm(raw, TAG, &h->session),
		      REMAPPR_CRYPTO_OK);
	remappr_crypto_zeroize(raw, sizeof(raw));
	h->tx = 0;
}

static void make_nonce(uint8_t n[NONCE], uint8_t dir, uint32_t ctr)
{
	memset(n, 0, NONCE);
	n[0] = dir;
	n[1] = (uint8_t)(ctr & 0xFF);
	n[2] = (uint8_t)((ctr >> 8) & 0xFF);
	n[3] = (uint8_t)((ctr >> 16) & 0xFF);
	n[4] = (uint8_t)((ctr >> 24) & 0xFF);
}

/* Host seals a command -> envelope (counter | ct | tag), dir host->device=0. */
static size_t host_seal(struct host *h, const uint8_t *plain, size_t len,
			uint8_t *env, size_t cap)
{
	uint8_t nonce[NONCE];
	size_t n = 0;

	zassert_true(cap >= len + 4 + TAG);
	env[0] = (uint8_t)(h->tx & 0xFF);
	env[1] = (uint8_t)((h->tx >> 8) & 0xFF);
	env[2] = (uint8_t)((h->tx >> 16) & 0xFF);
	env[3] = (uint8_t)((h->tx >> 24) & 0xFF);
	make_nonce(nonce, 0U, h->tx);
	zassert_equal(remappr_crypto_aead_ccm_seal(h->session, TAG, nonce, NONCE,
						   env, 4, plain, len, &env[4],
						   cap - 4, &n),
		      REMAPPR_CRYPTO_OK);
	h->tx++;
	return 4 + n;
}

static void teardown_host(struct host *h)
{
	remappr_crypto_destroy_key(h->id);
	remappr_crypto_destroy_key(h->session);
}

/* ---- happy path ------------------------------------------------------ */

ZTEST(control_auth, test_handshake_and_round_trip)
{
	struct host h;
	struct remappr_control_auth dev = {0};
	uint8_t dev_pub[PK];

	host_make(&h);

	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	host_derive(&h, h.id, dev_pub);

	zassert_equal(remappr_control_auth_finish(&dev, h.pub, NULL),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_true(remappr_control_auth_established(&dev));
	zassert_mem_equal(remappr_control_auth_peer_pub(&dev), h.pub, PK);

	/* host -> device command */
	const uint8_t cmd[5] = {0x13, 0xAA, 0xBB, 0xCC, 0xDD};
	uint8_t env[5 + 4 + TAG];
	size_t env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env));
	uint8_t got[5];
	size_t got_len = 0;

	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_equal(got_len, sizeof(cmd));
	zassert_mem_equal(got, cmd, sizeof(cmd));

	/* device -> host response */
	const uint8_t resp[3] = {0x00, 0x01, 0x02};
	uint8_t renv[3 + 4 + TAG];
	size_t rlen = 0;

	zassert_equal(remappr_control_auth_seal(&dev, resp, sizeof(resp), renv,
						sizeof(renv), &rlen),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_equal(rlen, sizeof(resp) + 4 + TAG);

	/* host opens it (dir device->host=1, counter 0) */
	uint8_t rnonce[NONCE];
	uint8_t rout[3];
	size_t routl = 0;

	make_nonce(rnonce, 1U, 0U);
	zassert_equal(remappr_crypto_aead_ccm_open(h.session, TAG, rnonce, NONCE,
						   renv, 4, &renv[4], rlen - 4,
						   rout, sizeof(rout), &routl),
		      REMAPPR_CRYPTO_OK);
	zassert_mem_equal(rout, resp, sizeof(resp));

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- bond gate ------------------------------------------------------- */

ZTEST(control_auth, test_bond_match_and_mismatch)
{
	struct host h;
	struct remappr_control_auth dev = {0};
	uint8_t dev_pub[PK];

	host_make(&h);
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);

	/* Mismatched bond -> EAUTH, not established. */
	uint8_t wrong[PK];

	memcpy(wrong, h.pub, PK);
	wrong[0] ^= 0xFF;
	zassert_equal(remappr_control_auth_finish(&dev, h.pub, wrong),
		      REMAPPR_CTRL_AUTH_EAUTH);
	zassert_false(remappr_control_auth_established(&dev));

	/* Re-begin, correct bond -> OK. */
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	zassert_equal(remappr_control_auth_finish(&dev, h.pub, h.pub),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_true(remappr_control_auth_established(&dev));

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- possession: right bond, wrong private key ----------------------- */

ZTEST(control_auth, test_possession_required)
{
	struct host h;
	struct remappr_control_auth dev = {0};
	uint8_t dev_pub[PK];
	psa_key_id_t imposter = PSA_KEY_ID_NULL;

	host_make(&h);
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	/* Bond is the real host key, so FINISH succeeds... */
	zassert_equal(remappr_control_auth_finish(&dev, h.pub, h.pub),
		      REMAPPR_CTRL_AUTH_OK);

	/* ...but an attacker who lacks h.id derives the session from its OWN
	 * private key -> the sealed command fails to open. */
	zassert_equal(remappr_crypto_gen_x25519(&imposter), REMAPPR_CRYPTO_OK);
	host_derive(&h, imposter, dev_pub); /* wrong key into h.session */

	const uint8_t cmd[4] = {1, 2, 3, 4};
	uint8_t env[4 + 4 + TAG];
	size_t env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env));
	uint8_t got[4];
	size_t got_len = 0;

	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_EAUTH, "no possession -> reject");

	remappr_crypto_destroy_key(imposter);
	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- tamper + replay ------------------------------------------------- */

ZTEST(control_auth, test_tamper_and_replay)
{
	struct host h;
	struct remappr_control_auth dev = {0};
	uint8_t dev_pub[PK];

	host_make(&h);
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	host_derive(&h, h.id, dev_pub);
	zassert_equal(remappr_control_auth_finish(&dev, h.pub, h.pub),
		      REMAPPR_CTRL_AUTH_OK);

	const uint8_t cmd[6] = {9, 8, 7, 6, 5, 4};
	uint8_t env[6 + 4 + TAG];
	size_t env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env));
	uint8_t got[6];
	size_t got_len = 0;

	/* Tampered ciphertext -> EAUTH. */
	uint8_t bad[6 + 4 + TAG];

	memcpy(bad, env, env_len);
	bad[6] ^= 0x80; /* a ciphertext byte (past the 4-byte counter) */
	zassert_equal(remappr_control_auth_open(&dev, bad, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_EAUTH);

	/* Genuine frame opens. */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_mem_equal(got, cmd, sizeof(cmd));

	/* Replaying the same frame (counter not strictly increasing) -> EREPLAY. */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_EREPLAY);

	/* A fresh, higher-counter frame is accepted. */
	const uint8_t cmd2[6] = {1, 1, 2, 3, 5, 8};
	uint8_t env2[6 + 4 + TAG];
	size_t env2_len = host_seal(&h, cmd2, sizeof(cmd2), env2, sizeof(env2));

	zassert_equal(remappr_control_auth_open(&dev, env2, env2_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_mem_equal(got, cmd2, sizeof(cmd2));

	/* The older frame is now stale -> EREPLAY. */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_EREPLAY);

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- state machine errors ------------------------------------------- */

ZTEST(control_auth, test_state_errors)
{
	struct remappr_control_auth dev = {0};
	uint8_t dev_pub[PK];
	uint8_t buf[32];
	size_t n = 0;

	/* finish before begin -> ESTATE */
	uint8_t fake_pub[PK] = {0};

	zassert_equal(remappr_control_auth_finish(&dev, fake_pub, NULL),
		      REMAPPR_CTRL_AUTH_ESTATE);
	/* open/seal before established -> ESTATE */
	zassert_equal(remappr_control_auth_open(&dev, buf, 24, buf, sizeof(buf),
						&n),
		      REMAPPR_CTRL_AUTH_ESTATE);
	zassert_equal(remappr_control_auth_seal(&dev, buf, 4, buf, sizeof(buf),
						&n),
		      REMAPPR_CTRL_AUTH_ESTATE);

	/* begin with too-small out -> ENOSPC */
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, PK - 1),
		      REMAPPR_CTRL_AUTH_ENOSPC);

	remappr_control_auth_reset(&dev);
}

/* ---- edge cases (review hardening) ----------------------------------- */

static void establish(struct remappr_control_auth *dev, struct host *h)
{
	uint8_t dev_pub[PK];

	host_make(h);
	zassert_equal(remappr_control_auth_begin(dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	host_derive(h, h->id, dev_pub);
	zassert_equal(remappr_control_auth_finish(dev, h->pub, h->pub),
		      REMAPPR_CTRL_AUTH_OK);
}

/* A key-holding peer must not be able to jam rx_last high on the first frame:
 * the first accepted frame is pinned to counter 0. */
ZTEST(control_auth, test_first_frame_must_be_zero)
{
	struct host h;
	struct remappr_control_auth dev = {0};

	establish(&dev, &h);

	const uint8_t cmd[4] = {1, 2, 3, 4};
	uint8_t env[4 + 4 + TAG];
	uint8_t got[4];
	size_t got_len = 0;

	/* First frame at a high counter is rejected (would otherwise jam rx_last). */
	h.tx = 0xFFFFFFFEU;
	size_t env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env));

	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_EREPLAY, "non-zero first frame rejected");

	/* The legitimate first frame (counter 0) is still accepted afterwards. */
	h.tx = 0U;
	env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env));
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_mem_equal(got, cmd, sizeof(cmd));

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

ZTEST(control_auth, test_zero_length_payload)
{
	struct host h;
	struct remappr_control_auth dev = {0};

	establish(&dev, &h);

	/* host -> device empty command */
	uint8_t env[4 + TAG];
	uint8_t dummy = 0;
	size_t env_len = host_seal(&h, &dummy, 0, env, sizeof(env));

	zassert_equal(env_len, 4 + TAG);

	uint8_t got = 0xEE;
	size_t got_len = 99;

	zassert_equal(remappr_control_auth_open(&dev, env, env_len, &got, 1,
						&got_len),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_equal(got_len, 0, "empty payload decodes");

	/* device -> host empty response seals to just counter + tag */
	uint8_t renv[4 + TAG];
	size_t rlen = 0;

	zassert_equal(remappr_control_auth_seal(&dev, &dummy, 0, renv,
						sizeof(renv), &rlen),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_equal(rlen, 4 + TAG);

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

ZTEST(control_auth, test_tx_counter_overflow_refused)
{
	struct host h;
	struct remappr_control_auth dev = {0};

	establish(&dev, &h);

	const uint8_t resp[2] = {0xAB, 0xCD};
	uint8_t out[2 + 4 + TAG];
	size_t out_len = 0;

	/* At the counter ceiling, sealing refuses (rekey required) rather than
	 * wrapping the counter and reusing a nonce. */
	dev.tx_counter = UINT32_MAX;
	zassert_equal(remappr_control_auth_seal(&dev, resp, sizeof(resp), out,
						sizeof(out), &out_len),
		      REMAPPR_CTRL_AUTH_ESTATE, "counter ceiling refuses");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* §19 single-active-connection / DoS: a BEGIN against a LIVE session must NOT
 * tear it down before the new host authenticates at FINISH. A foreign BEGIN —
 * and a foreign FINISH that fails the bond gate — must leave the established
 * host's session fully intact (it was the BEGIN-resets-before-bond-check DoS). */
ZTEST(control_auth, test_begin_preserves_live_session_until_authenticated)
{
	struct host h; /* the legitimate, bonded host */
	struct host f; /* a foreign attacker */
	struct remappr_control_auth dev = {0};
	uint8_t dev_pub[PK];
	uint8_t cmd[4] = {0x11, 0x22, 0x33, 0x44};
	uint8_t env[4 + 4 + TAG];
	uint8_t got[4];
	size_t got_len = 0;
	size_t env_len;

	host_make(&h);
	host_make(&f);

	/* Establish the legit session, bond-enforced to h, and prove a round-trip. */
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	host_derive(&h, h.id, dev_pub);
	zassert_equal(remappr_control_auth_finish(&dev, h.pub, h.pub),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_true(remappr_control_auth_established(&dev));

	env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env)); /* ctr 0 */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_mem_equal(got, cmd, sizeof(cmd));

	/* ATTACK 1 — a foreign BEGIN must STAGE, not reset: the live session stays
	 * established and h's traffic keeps flowing. */
	uint8_t foreign_pub[PK];

	zassert_equal(remappr_control_auth_begin(&dev, foreign_pub,
						 sizeof(foreign_pub)),
		      (int)PK);
	zassert_true(remappr_control_auth_established(&dev),
		     "foreign BEGIN dropped the live session");

	env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env)); /* ctr 1 */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK, "live session broke after a foreign BEGIN");

	/* ATTACK 2 — the foreign FINISH presents f's key, but the bond enforces h,
	 * so EAUTH and the established session is still h's (DoS averted). */
	zassert_equal(remappr_control_auth_finish(&dev, f.pub, h.pub),
		      REMAPPR_CTRL_AUTH_EAUTH);
	zassert_true(remappr_control_auth_established(&dev),
		     "foreign FINISH dropped the live session");
	zassert_mem_equal(remappr_control_auth_peer_pub(&dev), h.pub, PK,
			  "session owner changed after a failed foreign FINISH");

	env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env)); /* ctr 2 */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK, "DoS: live session lost to a foreign FINISH");

	/* LEGIT REKEY — h re-handshakes; the new session commits and resets the
	 * counters (the staged pub is what h must derive over). */
	zassert_equal(remappr_control_auth_begin(&dev, dev_pub, sizeof(dev_pub)),
		      (int)PK);
	host_derive(&h, h.id, dev_pub); /* fresh h.session, h.tx = 0 */
	zassert_equal(remappr_control_auth_finish(&dev, h.pub, h.pub),
		      REMAPPR_CTRL_AUTH_OK);
	zassert_true(remappr_control_auth_established(&dev));

	env_len = host_seal(&h, cmd, sizeof(cmd), env, sizeof(env)); /* ctr 0 */
	zassert_equal(remappr_control_auth_open(&dev, env, env_len, got,
						sizeof(got), &got_len),
		      REMAPPR_CTRL_AUTH_OK, "rekey session does not work");
	zassert_mem_equal(got, cmd, sizeof(cmd));

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
	teardown_host(&f);
}

ZTEST_SUITE(control_auth, NULL, NULL, NULL, NULL, NULL);
