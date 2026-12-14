/*
 * Shared PSA helpers for the §17 pairing/session implementation. Internal —
 * not part of the public API.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_RADIO_CRYPTO_INTERNAL_H_
#define REMAPPR_RADIO_CRYPTO_INTERNAL_H_

#include <remappr/radio_crypto.h>

/* HKDF info strings — DOMAIN SEPARATION (§17). Frozen: changing one is a
 * protocol break (version-bump at pairing). */
#define RC_INFO_LTK         "remappr-2g4 ltk v1"
#define RC_INFO_CONFIRM_DEV "remappr-2g4 confirm dev v1"
#define RC_INFO_CONFIRM_DGL "remappr-2g4 confirm dgl v1"
#define RC_INFO_KEY_INPUT   "remappr-2g4 input v1"
#define RC_INFO_KEY_CTRL    "remappr-2g4 ctrl v1"

/* Transcript label, hashed ahead of REQ || RSP. */
#define RC_TRANSCRIPT_LABEL "remappr-pair-v1"

#define RC_TRANSCRIPT_HASH_LEN 32U /* SHA-256 */

/** Ensure psa_crypto_init() ran (idempotent). */
int rc_psa_ready(void);

/** Generate an ephemeral X25519 keypair for ECDH+HKDF key agreement. */
int rc_gen_x25519(psa_key_id_t *key);

/** Export the 32-byte X25519 public key of @p key. */
int rc_export_pub(psa_key_id_t key, uint8_t pub[REMAPPR_PAIR_PUBKEY_LEN]);

/** SHA-256(label || req || rsp) — the pairing transcript hash. */
int rc_transcript_hash(const uint8_t *req, size_t req_len,
		       const uint8_t *rsp, size_t rsp_len,
		       uint8_t out[RC_TRANSCRIPT_HASH_LEN]);

/** LTK = ECDH(priv, peer_pub) -> HKDF-SHA256(salt=transcript, info=LTK). */
int rc_derive_ltk(psa_key_id_t priv,
		  const uint8_t peer_pub[REMAPPR_PAIR_PUBKEY_LEN],
		  const uint8_t transcript[RC_TRANSCRIPT_HASH_LEN],
		  uint8_t ltk[REMAPPR_RADIO_LTK_LEN]);

/** HKDF-SHA256 with a raw-bytes secret: out = HKDF(secret, salt, info). */
int rc_hkdf(const uint8_t *secret, size_t secret_len,
	    const uint8_t *salt, size_t salt_len,
	    const char *info, uint8_t *out, size_t out_len);

/** Constant-time comparison. @return true iff equal. */
bool rc_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

/** Best-effort zeroization that the optimizer must not elide. */
void rc_zeroize(void *buf, size_t len);

#endif /* REMAPPR_RADIO_CRYPTO_INTERNAL_H_ */
