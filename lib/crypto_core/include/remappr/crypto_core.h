/*
 * Remappr shared crypto core (architecture plan §17/§19).
 *
 * One PSA-Crypto implementation of the primitives both session layers need:
 * X25519 keygen/export, ECDH+HKDF-SHA256 key agreement, raw-secret HKDF,
 * AES-128-CCM AEAD seal/open, a CSPRNG, constant-time compare and zeroization.
 * The §17 radio pairing/session (lib/radio_crypto) and the §19 control-plane
 * auth (lib/control_auth) both build on this so the primitives live once.
 *
 * This layer is label/wire-AGNOSTIC: every domain-separation string, salt,
 * nonce, and tag length is passed in by the caller, so each protocol keeps its
 * own frozen constants. The platform must provide PSA Crypto (nrf_security on
 * Nordic, mbedTLS elsewhere incl. native_sim, where this is unit-tested).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CRYPTO_CORE_H_
#define REMAPPR_CRYPTO_CORE_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <psa/crypto.h>

#ifdef __cplusplus
extern "C" {
#endif

enum remappr_crypto_result {
	REMAPPR_CRYPTO_OK     = 0,
	REMAPPR_CRYPTO_EINVAL = -1, /* NULL arg / bad length            */
	REMAPPR_CRYPTO_ECRYPTO = -2, /* underlying PSA operation failed   */
};

#define REMAPPR_CRYPTO_X25519_PUBLIC_LEN 32U
#define REMAPPR_CRYPTO_AES128_KEY_LEN    16U
#define REMAPPR_CRYPTO_SHA256_LEN        32U

/** Ensure psa_crypto_init() ran (idempotent). */
int remappr_crypto_init(void);

/** Fill @p buf with @p len CSPRNG bytes. */
int remappr_crypto_random(uint8_t *buf, size_t len);

/** Generate an ephemeral X25519 keypair (usage = DERIVE for ECDH+HKDF). */
int remappr_crypto_gen_x25519(psa_key_id_t *out_key);

/** Export the 32-byte X25519 public key of @p key. */
int remappr_crypto_export_x25519_public(
	psa_key_id_t key, uint8_t pub[REMAPPR_CRYPTO_X25519_PUBLIC_LEN]);

/** Destroy a key (no-op on PSA_KEY_ID_NULL). */
void remappr_crypto_destroy_key(psa_key_id_t key);

/** HKDF-SHA256 over a raw-bytes secret: out = HKDF(secret, salt, info). */
int remappr_crypto_hkdf(const uint8_t *secret, size_t secret_len,
			const uint8_t *salt, size_t salt_len,
			const char *info, uint8_t *out, size_t out_len);

/**
 * ECDH(@p priv, @p peer_pub) feeding HKDF-SHA256(salt, info) in one PSA
 * key-agreement+KDF operation. @p out receives @p out_len derived bytes.
 */
int remappr_crypto_ecdh_hkdf(
	psa_key_id_t priv,
	const uint8_t peer_pub[REMAPPR_CRYPTO_X25519_PUBLIC_LEN],
	const uint8_t *salt, size_t salt_len, const char *info, uint8_t *out,
	size_t out_len);

/**
 * Import a 16-byte AES-128 key bound to AES-CCM with a @p tag_len-byte tag
 * (the key's algorithm policy is the shortened-tag CCM, so it can only be used
 * with that exact tag length). @p out_key receives the PSA key id.
 */
int remappr_crypto_import_aes128_ccm(
	const uint8_t key[REMAPPR_CRYPTO_AES128_KEY_LEN], size_t tag_len,
	psa_key_id_t *out_key);

/**
 * AES-CCM seal: encrypt @p plain (@p plain_len bytes) with @p aad authenticated,
 * producing @p plain_len + @p tag_len bytes in @p out. @p key must have been
 * imported for the same @p tag_len.
 */
int remappr_crypto_aead_ccm_seal(psa_key_id_t key, size_t tag_len,
				 const uint8_t *nonce, size_t nonce_len,
				 const uint8_t *aad, size_t aad_len,
				 const uint8_t *plain, size_t plain_len,
				 uint8_t *out, size_t out_cap, size_t *out_len);

/**
 * AES-CCM open: verify+decrypt @p cipher (@p cipher_len = payload + @p tag_len)
 * with @p aad, producing the plaintext in @p out. Returns REMAPPR_CRYPTO_ECRYPTO
 * on a tag mismatch (the caller decides whether that is an attack signal).
 */
int remappr_crypto_aead_ccm_open(psa_key_id_t key, size_t tag_len,
				 const uint8_t *nonce, size_t nonce_len,
				 const uint8_t *aad, size_t aad_len,
				 const uint8_t *cipher, size_t cipher_len,
				 uint8_t *out, size_t out_cap, size_t *out_len);

/**
 * HMAC-SHA256 keyed MAC over @p data (@p data_len bytes), written to @p out
 * truncated to its @p out_len leading bytes (1..REMAPPR_CRYPTO_SHA256_LEN).
 * @p key is the raw MAC key of @p key_len bytes. Wire-AGNOSTIC: the caller
 * frames the covered bytes (domain-separation label, message type, epoch, …)
 * and picks the truncation length. @return REMAPPR_CRYPTO_OK on success.
 */
int remappr_crypto_hmac_sha256(const uint8_t *key, size_t key_len,
			       const uint8_t *data, size_t data_len,
			       uint8_t *out, size_t out_len);

/** Constant-time comparison. @return true iff the @p len bytes are equal. */
bool remappr_crypto_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

/** Best-effort zeroization the optimizer must not elide. */
void remappr_crypto_zeroize(void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CRYPTO_CORE_H_ */
