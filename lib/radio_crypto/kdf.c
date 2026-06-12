/*
 * PSA plumbing shared by pairing and session (§17): X25519 keygen, the
 * pairing transcript hash, ECDH+HKDF LTK derivation, raw-secret HKDF,
 * constant-time compare and zeroization.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "radio_crypto_internal.h"

#include <string.h>

/* ECDH output feeds HKDF-SHA256 directly — one PSA key-agreement+KDF op. */
#define RC_AGREE_ALG \
	PSA_ALG_KEY_AGREEMENT(PSA_ALG_ECDH, PSA_ALG_HKDF(PSA_ALG_SHA_256))

int rc_psa_ready(void)
{
	return (psa_crypto_init() == PSA_SUCCESS) ? REMAPPR_RC_OK
						  : REMAPPR_RC_ECRYPTO;
}

int rc_gen_x25519(psa_key_id_t *key)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	psa_status_t st;

	psa_set_key_type(&attr,
			 PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
	psa_set_key_bits(&attr, 255);
	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
	psa_set_key_algorithm(&attr, RC_AGREE_ALG);

	st = psa_generate_key(&attr, key);
	psa_reset_key_attributes(&attr);
	return (st == PSA_SUCCESS) ? REMAPPR_RC_OK : REMAPPR_RC_ECRYPTO;
}

int rc_export_pub(psa_key_id_t key, uint8_t pub[REMAPPR_PAIR_PUBKEY_LEN])
{
	size_t len = 0;
	psa_status_t st = psa_export_public_key(key, pub,
						REMAPPR_PAIR_PUBKEY_LEN, &len);

	if (st != PSA_SUCCESS || len != REMAPPR_PAIR_PUBKEY_LEN) {
		return REMAPPR_RC_ECRYPTO;
	}
	return REMAPPR_RC_OK;
}

int rc_transcript_hash(const uint8_t *req, size_t req_len,
		       const uint8_t *rsp, size_t rsp_len,
		       uint8_t out[RC_TRANSCRIPT_HASH_LEN])
{
	psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
	size_t len = 0;

	if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS ||
	    psa_hash_update(&op, (const uint8_t *)RC_TRANSCRIPT_LABEL,
			    sizeof(RC_TRANSCRIPT_LABEL) - 1) != PSA_SUCCESS ||
	    psa_hash_update(&op, req, req_len) != PSA_SUCCESS ||
	    psa_hash_update(&op, rsp, rsp_len) != PSA_SUCCESS ||
	    psa_hash_finish(&op, out, RC_TRANSCRIPT_HASH_LEN,
			    &len) != PSA_SUCCESS ||
	    len != RC_TRANSCRIPT_HASH_LEN) {
		psa_hash_abort(&op);
		return REMAPPR_RC_ECRYPTO;
	}
	return REMAPPR_RC_OK;
}

int rc_derive_ltk(psa_key_id_t priv,
		  const uint8_t peer_pub[REMAPPR_PAIR_PUBKEY_LEN],
		  const uint8_t transcript[RC_TRANSCRIPT_HASH_LEN],
		  uint8_t ltk[REMAPPR_RADIO_LTK_LEN])
{
	psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;

	if (psa_key_derivation_setup(&op, RC_AGREE_ALG) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
					   transcript,
					   RC_TRANSCRIPT_HASH_LEN) != PSA_SUCCESS ||
	    psa_key_derivation_key_agreement(&op,
					     PSA_KEY_DERIVATION_INPUT_SECRET,
					     priv, peer_pub,
					     REMAPPR_PAIR_PUBKEY_LEN) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO,
					   (const uint8_t *)RC_INFO_LTK,
					   sizeof(RC_INFO_LTK) - 1) != PSA_SUCCESS ||
	    psa_key_derivation_output_bytes(&op, ltk,
					    REMAPPR_RADIO_LTK_LEN) != PSA_SUCCESS) {
		psa_key_derivation_abort(&op);
		return REMAPPR_RC_ECRYPTO;
	}
	psa_key_derivation_abort(&op);
	return REMAPPR_RC_OK;
}

int rc_hkdf(const uint8_t *secret, size_t secret_len,
	    const uint8_t *salt, size_t salt_len,
	    const char *info, uint8_t *out, size_t out_len)
{
	psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;

	if (psa_key_derivation_setup(&op,
				     PSA_ALG_HKDF(PSA_ALG_SHA_256)) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT,
					   salt, salt_len) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET,
					   secret, secret_len) != PSA_SUCCESS ||
	    psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO,
					   (const uint8_t *)info,
					   strlen(info)) != PSA_SUCCESS ||
	    psa_key_derivation_output_bytes(&op, out, out_len) != PSA_SUCCESS) {
		psa_key_derivation_abort(&op);
		return REMAPPR_RC_ECRYPTO;
	}
	psa_key_derivation_abort(&op);
	return REMAPPR_RC_OK;
}

bool rc_ct_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
	volatile uint8_t diff = 0U;

	for (size_t i = 0; i < len; i++) {
		diff |= (uint8_t)(a[i] ^ b[i]);
	}
	return diff == 0U;
}

void rc_zeroize(void *buf, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)buf;

	while (len-- > 0U) {
		*p++ = 0U;
	}
}
