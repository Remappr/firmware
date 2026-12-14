/*
 * Shared crypto-core unit tests (§17/§19): X25519 keygen/export, ECDH+HKDF
 * agreement (both sides derive the same secret), raw HKDF determinism,
 * AES-128-CCM seal/open round-trip + tamper/aad/key rejection, CSPRNG, and the
 * constant-time compare / zeroize helpers. PSA-backed on native_sim (mbedTLS).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/crypto_core.h>
#include <zephyr/ztest.h>
#include <string.h>

static bool all_zero(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (p[i] != 0U) {
			return false;
		}
	}
	return true;
}

/* ---- RNG ------------------------------------------------------------- */

ZTEST(crypto_core, test_init_and_random)
{
	zassert_equal(remappr_crypto_init(), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_init(), REMAPPR_CRYPTO_OK, "idempotent");

	uint8_t a[32], b[32];

	zassert_equal(remappr_crypto_random(a, sizeof(a)), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_random(b, sizeof(b)), REMAPPR_CRYPTO_OK);
	zassert_false(all_zero(a, sizeof(a)));
	zassert_true(memcmp(a, b, sizeof(a)) != 0, "two draws differ");
}

/* ---- X25519 + ECDH/HKDF agreement ------------------------------------ */

ZTEST(crypto_core, test_ecdh_hkdf_agreement)
{
	psa_key_id_t ka = PSA_KEY_ID_NULL, kb = PSA_KEY_ID_NULL;
	uint8_t pa[32], pb[32];

	zassert_equal(remappr_crypto_gen_x25519(&ka), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_gen_x25519(&kb), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_export_x25519_public(ka, pa),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_export_x25519_public(kb, pb),
		      REMAPPR_CRYPTO_OK);
	zassert_false(all_zero(pa, sizeof(pa)));
	zassert_true(memcmp(pa, pb, sizeof(pa)) != 0, "distinct pubkeys");

	const uint8_t salt[8] = "saltsalt";
	uint8_t sa[32], sb[32];

	/* A: ECDH(privA, pubB); B: ECDH(privB, pubA) -> same shared secret. */
	zassert_equal(remappr_crypto_ecdh_hkdf(ka, pb, salt, sizeof(salt),
					       "remappr-test v1", sa, sizeof(sa)),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_ecdh_hkdf(kb, pa, salt, sizeof(salt),
					       "remappr-test v1", sb, sizeof(sb)),
		      REMAPPR_CRYPTO_OK);
	zassert_mem_equal(sa, sb, sizeof(sa), "both sides agree");
	zassert_false(all_zero(sa, sizeof(sa)));

	/* A different info string yields a different secret from the same DH. */
	uint8_t sc[32];

	zassert_equal(remappr_crypto_ecdh_hkdf(ka, pb, salt, sizeof(salt),
					       "remappr-test v2", sc, sizeof(sc)),
		      REMAPPR_CRYPTO_OK);
	zassert_true(memcmp(sa, sc, sizeof(sa)) != 0, "info domain-separates");

	remappr_crypto_destroy_key(ka);
	remappr_crypto_destroy_key(kb);
}

/* ---- raw HKDF -------------------------------------------------------- */

ZTEST(crypto_core, test_hkdf_determinism)
{
	const uint8_t secret[16] = {1, 2, 3, 4, 5, 6, 7, 8,
				    9, 10, 11, 12, 13, 14, 15, 16};
	const uint8_t salt[8] = {9, 9, 9, 9, 9, 9, 9, 9};
	uint8_t o1[32], o2[32], o3[32];

	zassert_equal(remappr_crypto_hkdf(secret, sizeof(secret), salt,
					  sizeof(salt), "k", o1, sizeof(o1)),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_hkdf(secret, sizeof(secret), salt,
					  sizeof(salt), "k", o2, sizeof(o2)),
		      REMAPPR_CRYPTO_OK);
	zassert_mem_equal(o1, o2, sizeof(o1), "deterministic");

	const uint8_t salt2[8] = {1, 1, 1, 1, 1, 1, 1, 1};

	zassert_equal(remappr_crypto_hkdf(secret, sizeof(secret), salt2,
					  sizeof(salt2), "k", o3, sizeof(o3)),
		      REMAPPR_CRYPTO_OK);
	zassert_true(memcmp(o1, o3, sizeof(o1)) != 0, "salt matters");
}

/* ---- AES-128-CCM seal/open ------------------------------------------- */

static psa_key_id_t import_key(size_t tag_len)
{
	const uint8_t raw[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
				 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};
	psa_key_id_t k = PSA_KEY_ID_NULL;

	zassert_equal(remappr_crypto_import_aes128_ccm(raw, tag_len, &k),
		      REMAPPR_CRYPTO_OK);
	return k;
}

ZTEST(crypto_core, test_aead_round_trip)
{
	psa_key_id_t k = import_key(16);
	const uint8_t nonce[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
	const uint8_t aad[2] = {0xDE, 0xAD};
	const uint8_t plain[8] = {0x11, 0x22, 0x33, 0x44,
				  0x55, 0x66, 0x77, 0x88};
	uint8_t ct[8 + 16];
	size_t ctl = 0;

	zassert_equal(remappr_crypto_aead_ccm_seal(k, 16, nonce, sizeof(nonce),
						   aad, sizeof(aad), plain,
						   sizeof(plain), ct, sizeof(ct),
						   &ctl),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(ctl, sizeof(plain) + 16);
	zassert_true(memcmp(ct, plain, sizeof(plain)) != 0, "ciphertext differs");

	uint8_t out[8];
	size_t outl = 0;

	zassert_equal(remappr_crypto_aead_ccm_open(k, 16, nonce, sizeof(nonce),
						   aad, sizeof(aad), ct, ctl,
						   out, sizeof(out), &outl),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(outl, sizeof(plain));
	zassert_mem_equal(out, plain, sizeof(plain), "round-trip");

	remappr_crypto_destroy_key(k);
}

ZTEST(crypto_core, test_aead_rejections)
{
	psa_key_id_t k = import_key(16);
	const uint8_t nonce[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
	const uint8_t aad[2] = {0xDE, 0xAD};
	const uint8_t plain[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint8_t ct[8 + 16];
	size_t ctl = 0;
	uint8_t out[8];
	size_t outl = 0;

	zassert_equal(remappr_crypto_aead_ccm_seal(k, 16, nonce, sizeof(nonce),
						   aad, sizeof(aad), plain,
						   sizeof(plain), ct, sizeof(ct),
						   &ctl),
		      REMAPPR_CRYPTO_OK);

	/* Tampered ciphertext fails. */
	uint8_t bad[8 + 16];

	memcpy(bad, ct, ctl);
	bad[0] ^= 0xFFU;
	zassert_equal(remappr_crypto_aead_ccm_open(k, 16, nonce, sizeof(nonce),
						   aad, sizeof(aad), bad, ctl,
						   out, sizeof(out), &outl),
		      REMAPPR_CRYPTO_ECRYPTO, "tamper rejected");

	/* Wrong AAD fails. */
	const uint8_t aad2[2] = {0xDE, 0xAE};

	zassert_equal(remappr_crypto_aead_ccm_open(k, 16, nonce, sizeof(nonce),
						   aad2, sizeof(aad2), ct, ctl,
						   out, sizeof(out), &outl),
		      REMAPPR_CRYPTO_ECRYPTO, "aad mismatch rejected");

	/* Wrong key fails. */
	const uint8_t raw2[16] = {0};
	psa_key_id_t k2 = PSA_KEY_ID_NULL;

	zassert_equal(remappr_crypto_import_aes128_ccm(raw2, 16, &k2),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_aead_ccm_open(k2, 16, nonce, sizeof(nonce),
						   aad, sizeof(aad), ct, ctl,
						   out, sizeof(out), &outl),
		      REMAPPR_CRYPTO_ECRYPTO, "wrong key rejected");

	remappr_crypto_destroy_key(k);
	remappr_crypto_destroy_key(k2);
}

/* ---- helpers --------------------------------------------------------- */

ZTEST(crypto_core, test_ct_equal_and_zeroize)
{
	uint8_t a[4] = {1, 2, 3, 4};
	uint8_t b[4] = {1, 2, 3, 4};
	uint8_t c[4] = {1, 2, 3, 5};

	zassert_true(remappr_crypto_ct_equal(a, b, 4));
	zassert_false(remappr_crypto_ct_equal(a, c, 4));

	remappr_crypto_zeroize(a, sizeof(a));
	zassert_true(all_zero(a, sizeof(a)), "zeroized");
}

/* ---- HMAC-SHA256 (N5b cluster election/roster MAC) ------------------- */

/* RFC 4231 Test Case 1: key = 0x0b x20, data = "Hi There". */
ZTEST(crypto_core, test_hmac_sha256_known_answer)
{
	const uint8_t key[20] = {0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b,
				 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b,
				 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b};
	const uint8_t data[8] = {0x48, 0x69, 0x20, 0x54, 0x68, 0x65, 0x72, 0x65};
	const uint8_t expect[REMAPPR_CRYPTO_SHA256_LEN] = {
		0xb0, 0x34, 0x4c, 0x61, 0xd8, 0xdb, 0x38, 0x53,
		0x5c, 0xa8, 0xaf, 0xce, 0xaf, 0x0b, 0xf1, 0x2b,
		0x88, 0x1d, 0xc2, 0x00, 0xc9, 0x83, 0x3d, 0xa7,
		0x26, 0xe9, 0x37, 0x6c, 0x2e, 0x32, 0xcf, 0xf7};
	uint8_t out[REMAPPR_CRYPTO_SHA256_LEN];
	uint8_t t8[8];

	zassert_equal(remappr_crypto_hmac_sha256(key, sizeof(key), data,
						 sizeof(data), out, sizeof(out)),
		      REMAPPR_CRYPTO_OK);
	zassert_mem_equal(out, expect, sizeof(expect), "RFC 4231 TC1");

	/* Left-truncation to 8 bytes = the leading 8 bytes of the full tag. */
	zassert_equal(remappr_crypto_hmac_sha256(key, sizeof(key), data,
						 sizeof(data), t8, sizeof(t8)),
		      REMAPPR_CRYPTO_OK);
	zassert_mem_equal(t8, expect, sizeof(t8), "truncation = leading bytes");
}

ZTEST(crypto_core, test_hmac_sha256_key_and_data_matter)
{
	const uint8_t k1[4] = {1, 2, 3, 4};
	const uint8_t k2[4] = {1, 2, 3, 5};
	const uint8_t d1[3] = {0xAA, 0xBB, 0xCC};
	const uint8_t d2[3] = {0xAA, 0xBB, 0xCD};
	uint8_t a[8], b[8], c[8];

	zassert_equal(remappr_crypto_hmac_sha256(k1, sizeof(k1), d1, sizeof(d1),
						 a, sizeof(a)),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_hmac_sha256(k2, sizeof(k2), d1, sizeof(d1),
						 b, sizeof(b)),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_hmac_sha256(k1, sizeof(k1), d2, sizeof(d2),
						 c, sizeof(c)),
		      REMAPPR_CRYPTO_OK);
	zassert_false(remappr_crypto_ct_equal(a, b, sizeof(a)), "key matters");
	zassert_false(remappr_crypto_ct_equal(a, c, sizeof(a)), "data matters");
}

ZTEST(crypto_core, test_hmac_sha256_einval)
{
	const uint8_t key[4] = {1, 2, 3, 4};
	const uint8_t data[4] = {5, 6, 7, 8};
	uint8_t out[REMAPPR_CRYPTO_SHA256_LEN];

	zassert_equal(remappr_crypto_hmac_sha256(NULL, 4, data, 4, out, 8),
		      REMAPPR_CRYPTO_EINVAL, "NULL key");
	zassert_equal(remappr_crypto_hmac_sha256(key, 4, NULL, 4, out, 8),
		      REMAPPR_CRYPTO_EINVAL, "NULL data");
	zassert_equal(remappr_crypto_hmac_sha256(key, 4, data, 4, NULL, 8),
		      REMAPPR_CRYPTO_EINVAL, "NULL out");
	zassert_equal(remappr_crypto_hmac_sha256(key, 4, data, 4, out, 0),
		      REMAPPR_CRYPTO_EINVAL, "zero out_len");
	zassert_equal(remappr_crypto_hmac_sha256(key, 4, data, 4, out,
						 REMAPPR_CRYPTO_SHA256_LEN + 1U),
		      REMAPPR_CRYPTO_EINVAL, "over-long out_len");
}

ZTEST_SUITE(crypto_core, NULL, NULL, NULL, NULL, NULL);
