/*
 * Remappr shared crypto core (see lib/crypto_core/include/remappr/crypto_core.h). One PSA-backed
 * implementation of X25519, ECDH+HKDF, HKDF, AES-128-CCM, CSPRNG, constant-time
 * compare and zeroization — label/wire-agnostic, so each protocol layer keeps
 * its own frozen constants.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/crypto_core.h>

#include <string.h>

/* ECDH output feeds HKDF-SHA256 directly — one PSA key-agreement+KDF op. */
#define CC_AGREE_ALG \
	PSA_ALG_KEY_AGREEMENT(PSA_ALG_ECDH, PSA_ALG_HKDF(PSA_ALG_SHA_256))

/* Keyed MAC for the §6 cluster control plane (election/roster auth). */
#define CC_HMAC_ALG PSA_ALG_HMAC(PSA_ALG_SHA_256)

int remappr_crypto_init(void)
{
	return (psa_crypto_init() == PSA_SUCCESS) ? REMAPPR_CRYPTO_OK
						  : REMAPPR_CRYPTO_ECRYPTO;
}

int remappr_crypto_random(uint8_t *buf, size_t len)
{
	if (buf == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}
	return (psa_generate_random(buf, len) == PSA_SUCCESS)
		       ? REMAPPR_CRYPTO_OK
		       : REMAPPR_CRYPTO_ECRYPTO;
}

int remappr_crypto_gen_x25519(psa_key_id_t *out_key)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	psa_status_t st;

	if (out_key == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	psa_set_key_type(&attr,
			 PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
	psa_set_key_bits(&attr, 255);
	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
	psa_set_key_algorithm(&attr, CC_AGREE_ALG);

	st = psa_generate_key(&attr, out_key);
	psa_reset_key_attributes(&attr);
	return (st == PSA_SUCCESS) ? REMAPPR_CRYPTO_OK : REMAPPR_CRYPTO_ECRYPTO;
}

int remappr_crypto_export_x25519_public(
	psa_key_id_t key, uint8_t pub[REMAPPR_CRYPTO_X25519_PUBLIC_LEN])
{
	size_t len = 0;
	psa_status_t st;

	if (pub == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}
	st = psa_export_public_key(key, pub, REMAPPR_CRYPTO_X25519_PUBLIC_LEN,
				   &len);
	if (st != PSA_SUCCESS || len != REMAPPR_CRYPTO_X25519_PUBLIC_LEN) {
		return REMAPPR_CRYPTO_ECRYPTO;
	}
	return REMAPPR_CRYPTO_OK;
}

void remappr_crypto_destroy_key(psa_key_id_t key)
{
	if (key != PSA_KEY_ID_NULL) {
		psa_destroy_key(key);
	}
}

int remappr_crypto_hkdf(const uint8_t *secret, size_t secret_len,
			const uint8_t *salt, size_t salt_len,
			const char *info, uint8_t *out, size_t out_len)
{
	psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;

	if (secret == NULL || salt == NULL || info == NULL || out == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	if (psa_key_derivation_setup(&op, PSA_ALG_HKDF(PSA_ALG_SHA_256)) !=
		    PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
					   salt, salt_len) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET,
					   secret, secret_len) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO,
					   (const uint8_t *)info,
					   strlen(info)) != PSA_SUCCESS ||
	    psa_key_derivation_output_bytes(&op, out, out_len) != PSA_SUCCESS) {
		psa_key_derivation_abort(&op);
		return REMAPPR_CRYPTO_ECRYPTO;
	}
	psa_key_derivation_abort(&op);
	return REMAPPR_CRYPTO_OK;
}

int remappr_crypto_ecdh_hkdf(
	psa_key_id_t priv,
	const uint8_t peer_pub[REMAPPR_CRYPTO_X25519_PUBLIC_LEN],
	const uint8_t *salt, size_t salt_len, const char *info, uint8_t *out,
	size_t out_len)
{
	psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;

	if (peer_pub == NULL || salt == NULL || info == NULL || out == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	if (psa_key_derivation_setup(&op, CC_AGREE_ALG) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
					   salt, salt_len) != PSA_SUCCESS ||
	    psa_key_derivation_key_agreement(
		    &op, PSA_KEY_DERIVATION_INPUT_SECRET, priv, peer_pub,
		    REMAPPR_CRYPTO_X25519_PUBLIC_LEN) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO,
					   (const uint8_t *)info,
					   strlen(info)) != PSA_SUCCESS ||
	    psa_key_derivation_output_bytes(&op, out, out_len) != PSA_SUCCESS) {
		psa_key_derivation_abort(&op);
		return REMAPPR_CRYPTO_ECRYPTO;
	}
	psa_key_derivation_abort(&op);
	return REMAPPR_CRYPTO_OK;
}

int remappr_crypto_import_aes128_ccm(
	const uint8_t key[REMAPPR_CRYPTO_AES128_KEY_LEN], size_t tag_len,
	psa_key_id_t *out_key)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	psa_status_t st;

	if (key == NULL || out_key == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
	psa_set_key_bits(&attr, 128);
	psa_set_key_usage_flags(&attr,
				PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
	psa_set_key_algorithm(
		&attr, PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_CCM, tag_len));
	st = psa_import_key(&attr, key, REMAPPR_CRYPTO_AES128_KEY_LEN, out_key);
	psa_reset_key_attributes(&attr);
	return (st == PSA_SUCCESS) ? REMAPPR_CRYPTO_OK : REMAPPR_CRYPTO_ECRYPTO;
}

int remappr_crypto_aead_ccm_seal(psa_key_id_t key, size_t tag_len,
				 const uint8_t *nonce, size_t nonce_len,
				 const uint8_t *aad, size_t aad_len,
				 const uint8_t *plain, size_t plain_len,
				 uint8_t *out, size_t out_cap, size_t *out_len)
{
	psa_status_t st;
	size_t n = 0;

	if (nonce == NULL || out == NULL || out_len == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	st = psa_aead_encrypt(
		key, PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_CCM, tag_len),
		nonce, nonce_len, aad, aad_len, plain, plain_len, out, out_cap,
		&n);
	if (st != PSA_SUCCESS || n != plain_len + tag_len) {
		return REMAPPR_CRYPTO_ECRYPTO;
	}
	*out_len = n;
	return REMAPPR_CRYPTO_OK;
}

int remappr_crypto_aead_ccm_open(psa_key_id_t key, size_t tag_len,
				 const uint8_t *nonce, size_t nonce_len,
				 const uint8_t *aad, size_t aad_len,
				 const uint8_t *cipher, size_t cipher_len,
				 uint8_t *out, size_t out_cap, size_t *out_len)
{
	psa_status_t st;
	size_t n = 0;

	if (nonce == NULL || cipher == NULL || out == NULL || out_len == NULL) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	st = psa_aead_decrypt(
		key, PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_CCM, tag_len),
		nonce, nonce_len, aad, aad_len, cipher, cipher_len, out, out_cap,
		&n);
	if (st != PSA_SUCCESS) {
		return REMAPPR_CRYPTO_ECRYPTO;
	}
	*out_len = n;
	return REMAPPR_CRYPTO_OK;
}

int remappr_crypto_hmac_sha256(const uint8_t *key, size_t key_len,
			       const uint8_t *data, size_t data_len,
			       uint8_t *out, size_t out_len)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t k = PSA_KEY_ID_NULL;
	uint8_t full[REMAPPR_CRYPTO_SHA256_LEN];
	size_t n = 0;
	psa_status_t st;

	if (key == NULL || data == NULL || out == NULL || out_len == 0U ||
	    out_len > REMAPPR_CRYPTO_SHA256_LEN) {
		return REMAPPR_CRYPTO_EINVAL;
	}

	psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
	psa_set_key_algorithm(&attr, CC_HMAC_ALG);
	st = psa_import_key(&attr, key, key_len, &k);
	psa_reset_key_attributes(&attr);
	if (st != PSA_SUCCESS) {
		return REMAPPR_CRYPTO_ECRYPTO;
	}

	/* Compute the full 32-byte tag, then take the leading out_len bytes
	 * (RFC 2104 left-truncation) so the caller can pick any tag length. */
	st = psa_mac_compute(k, CC_HMAC_ALG, data, data_len, full, sizeof(full),
			     &n);
	psa_destroy_key(k);
	if (st != PSA_SUCCESS || n != REMAPPR_CRYPTO_SHA256_LEN) {
		remappr_crypto_zeroize(full, sizeof(full));
		return REMAPPR_CRYPTO_ECRYPTO;
	}
	memcpy(out, full, out_len);
	remappr_crypto_zeroize(full, sizeof(full));
	return REMAPPR_CRYPTO_OK;
}

bool remappr_crypto_ct_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
	volatile uint8_t diff = 0U;

	for (size_t i = 0; i < len; i++) {
		diff |= (uint8_t)(a[i] ^ b[i]);
	}
	return diff == 0U;
}

void remappr_crypto_zeroize(void *buf, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)buf;

	while (len-- > 0U) {
		*p++ = 0U;
	}
}
