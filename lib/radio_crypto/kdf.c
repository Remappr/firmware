/*
 * PSA plumbing for §17 pairing/session. The generic primitives (X25519,
 * ECDH+HKDF, raw HKDF, constant-time compare, zeroization) now live once in
 * lib/crypto_core; this file keeps the radio-specific compositions — the frozen
 * domain-separation labels and the pairing transcript hash — and forwards the
 * generic work to the shared core.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "radio_crypto_internal.h"

#include <remappr/crypto_core.h>

#include <string.h>

static int map(int cc)
{
	return (cc == REMAPPR_CRYPTO_OK) ? REMAPPR_RC_OK : REMAPPR_RC_ECRYPTO;
}

int rc_psa_ready(void)
{
	return map(remappr_crypto_init());
}

int rc_gen_x25519(psa_key_id_t *key)
{
	return map(remappr_crypto_gen_x25519(key));
}

int rc_export_pub(psa_key_id_t key, uint8_t pub[REMAPPR_PAIR_PUBKEY_LEN])
{
	return map(remappr_crypto_export_x25519_public(key, pub));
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
	return map(remappr_crypto_ecdh_hkdf(priv, peer_pub, transcript,
					    RC_TRANSCRIPT_HASH_LEN, RC_INFO_LTK,
					    ltk, REMAPPR_RADIO_LTK_LEN));
}

int rc_hkdf(const uint8_t *secret, size_t secret_len,
	    const uint8_t *salt, size_t salt_len,
	    const char *info, uint8_t *out, size_t out_len)
{
	return map(remappr_crypto_hkdf(secret, secret_len, salt, salt_len, info,
				       out, out_len));
}

bool rc_ct_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
	return remappr_crypto_ct_equal(a, b, len);
}

void rc_zeroize(void *buf, size_t len)
{
	remappr_crypto_zeroize(buf, len);
}
