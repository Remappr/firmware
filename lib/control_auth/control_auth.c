/*
 * Remappr control-plane authentication — device side (see
 * lib/control_auth/include/remappr/control_auth.h). Pure device-side handshake FSM + AES-128-CCM
 * command envelope over lib/crypto_core. No Zephyr, persistence, or transport.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_auth.h>
#include <remappr/crypto_core.h>

#include <string.h>

/* Domain separation for the control session key (frozen — a change is a
 * protocol break the version negotiation would have to cover). */
#define CA_INFO_SESSION "remappr-ctrl-auth session v1"

#define CA_NONCE_LEN 13U
#define CA_DIR_HOST_TO_DEVICE 0U
#define CA_DIR_DEVICE_TO_HOST 1U

static uint32_t rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* CCM nonce: { direction u8 | counter LE 4 B | zero padding } = 13 bytes,
 * matching the radio session nonce discipline (direction-separated counters). */
static void make_nonce(uint8_t nonce[CA_NONCE_LEN], uint8_t dir, uint32_t counter)
{
	memset(nonce, 0, CA_NONCE_LEN);
	nonce[0] = dir;
	wr_le32(&nonce[1], counter);
}

void remappr_control_auth_reset(struct remappr_control_auth *s)
{
	if (s == NULL) {
		return;
	}
	remappr_crypto_destroy_key(s->ephemeral);
	remappr_crypto_destroy_key(s->session_key);
	remappr_crypto_destroy_key(s->pending_ephemeral);
	remappr_crypto_zeroize(s, sizeof(*s));
	s->ephemeral = PSA_KEY_ID_NULL;
	s->session_key = PSA_KEY_ID_NULL;
	s->pending_ephemeral = PSA_KEY_ID_NULL;
	s->state = REMAPPR_CTRL_AUTH_IDLE;
}

/* Drop a staged-rekey ephemeral without touching the live session (a foreign or
 * failed rekey attempt). */
static void clear_pending(struct remappr_control_auth *s)
{
	remappr_crypto_destroy_key(s->pending_ephemeral);
	s->pending_ephemeral = PSA_KEY_ID_NULL;
	remappr_crypto_zeroize(s->pending_device_pub, sizeof(s->pending_device_pub));
}

int remappr_control_auth_begin(struct remappr_control_auth *s, uint8_t *out,
			       size_t out_cap)
{
	if (s == NULL || out == NULL) {
		return REMAPPR_CTRL_AUTH_EINVAL;
	}
	if (out_cap < REMAPPR_CTRL_AUTH_PUBKEY_LEN) {
		return REMAPPR_CTRL_AUTH_ENOSPC;
	}

	/* A BEGIN against a LIVE session must NOT tear it down before the new host
	 * is authenticated (the bond gate runs at FINISH) — otherwise a foreign
	 * BEGIN that can never complete would DoS the established host. Stage the
	 * new ephemeral aside; the live session keeps serving traffic until a
	 * FINISH passes the bond gate and atomically commits the replacement. */
	if (s->state == REMAPPR_CTRL_AUTH_ESTABLISHED) {
		psa_key_id_t eph = PSA_KEY_ID_NULL;
		uint8_t pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN];

		if (remappr_crypto_init() != REMAPPR_CRYPTO_OK ||
		    remappr_crypto_gen_x25519(&eph) != REMAPPR_CRYPTO_OK) {
			return REMAPPR_CTRL_AUTH_ECRYPTO; /* live session intact */
		}
		if (remappr_crypto_export_x25519_public(eph, pub) !=
		    REMAPPR_CRYPTO_OK) {
			remappr_crypto_destroy_key(eph);
			return REMAPPR_CTRL_AUTH_ECRYPTO;
		}
		/* Replace any earlier staged ephemeral (a re-BEGIN mid-rekey). */
		remappr_crypto_destroy_key(s->pending_ephemeral);
		s->pending_ephemeral = eph;
		memcpy(s->pending_device_pub, pub, sizeof(pub));
		memcpy(out, pub, sizeof(pub));
		return (int)REMAPPR_CTRL_AUTH_PUBKEY_LEN; /* stays ESTABLISHED */
	}

	/* No live session to protect: a fresh handshake replaces any half-done one. */
	remappr_control_auth_reset(s);

	if (remappr_crypto_init() != REMAPPR_CRYPTO_OK ||
	    remappr_crypto_gen_x25519(&s->ephemeral) != REMAPPR_CRYPTO_OK) {
		s->state = REMAPPR_CTRL_AUTH_FAILED;
		return REMAPPR_CTRL_AUTH_ECRYPTO;
	}
	if (remappr_crypto_export_x25519_public(s->ephemeral, s->device_pub) !=
	    REMAPPR_CRYPTO_OK) {
		remappr_control_auth_reset(s);
		s->state = REMAPPR_CTRL_AUTH_FAILED;
		return REMAPPR_CTRL_AUTH_ECRYPTO;
	}

	memcpy(out, s->device_pub, REMAPPR_CTRL_AUTH_PUBKEY_LEN);
	s->state = REMAPPR_CTRL_AUTH_AWAIT_FINISH;
	return (int)REMAPPR_CTRL_AUTH_PUBKEY_LEN;
}

int remappr_control_auth_finish(struct remappr_control_auth *s,
				const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN],
				const uint8_t *expected_bond)
{
	uint8_t salt[2 * REMAPPR_CTRL_AUTH_PUBKEY_LEN];
	uint8_t raw[REMAPPR_CRYPTO_AES128_KEY_LEN];
	psa_key_id_t new_key = PSA_KEY_ID_NULL;
	int rc;

	if (s == NULL || host_pub == NULL) {
		return REMAPPR_CTRL_AUTH_EINVAL;
	}

	/* A staged rekey (BEGIN issued while ESTABLISHED) commits over the live
	 * session ONLY if it authenticates; on any failure the live session is
	 * preserved. A fresh handshake (AWAIT_FINISH) keeps the legacy semantics. */
	bool rekey = (s->state == REMAPPR_CTRL_AUTH_ESTABLISHED &&
		      s->pending_ephemeral != PSA_KEY_ID_NULL);

	if (!rekey && s->state != REMAPPR_CTRL_AUTH_AWAIT_FINISH) {
		return REMAPPR_CTRL_AUTH_ESTATE;
	}

	psa_key_id_t eph = rekey ? s->pending_ephemeral : s->ephemeral;
	const uint8_t *dev_pub = rekey ? s->pending_device_pub : s->device_pub;

	/* Bond gate (constant-time) before any key material is derived. */
	if (expected_bond != NULL &&
	    !remappr_crypto_ct_equal(host_pub, expected_bond,
				     REMAPPR_CTRL_AUTH_PUBKEY_LEN)) {
		if (rekey) {
			clear_pending(s); /* reject impostor; live session lives on */
			return REMAPPR_CTRL_AUTH_EAUTH;
		}
		remappr_control_auth_reset(s);
		s->state = REMAPPR_CTRL_AUTH_FAILED;
		return REMAPPR_CTRL_AUTH_EAUTH;
	}

	/* Transcript salt binds the session key to both public keys. */
	memcpy(&salt[0], dev_pub, REMAPPR_CTRL_AUTH_PUBKEY_LEN);
	memcpy(&salt[REMAPPR_CTRL_AUTH_PUBKEY_LEN], host_pub,
	       REMAPPR_CTRL_AUTH_PUBKEY_LEN);

	rc = remappr_crypto_ecdh_hkdf(eph, host_pub, salt, sizeof(salt),
				      CA_INFO_SESSION, raw, sizeof(raw));
	if (rc == REMAPPR_CRYPTO_OK) {
		rc = remappr_crypto_import_aes128_ccm(raw, REMAPPR_CTRL_AUTH_TAG_LEN,
						      &new_key);
	}
	remappr_crypto_zeroize(raw, sizeof(raw));
	if (rc != REMAPPR_CRYPTO_OK) {
		if (rekey) {
			clear_pending(s); /* derivation failed; live session lives on */
			return REMAPPR_CTRL_AUTH_ECRYPTO;
		}
		remappr_control_auth_reset(s);
		s->state = REMAPPR_CTRL_AUTH_FAILED;
		return REMAPPR_CTRL_AUTH_ECRYPTO;
	}

	/* Commit: atomically adopt the new session, destroying all prior key
	 * material (the old session key on a rekey, both ephemerals always). */
	remappr_crypto_destroy_key(s->session_key);
	remappr_crypto_destroy_key(s->ephemeral);
	remappr_crypto_destroy_key(s->pending_ephemeral);
	s->ephemeral = PSA_KEY_ID_NULL;
	s->pending_ephemeral = PSA_KEY_ID_NULL;
	s->session_key = new_key;
	if (rekey) {
		memcpy(s->device_pub, s->pending_device_pub,
		       REMAPPR_CTRL_AUTH_PUBKEY_LEN);
		remappr_crypto_zeroize(s->pending_device_pub,
				       sizeof(s->pending_device_pub));
	}
	memcpy(s->host_pub, host_pub, REMAPPR_CTRL_AUTH_PUBKEY_LEN);
	s->tx_counter = 0U;
	s->rx_last = 0U;
	s->rx_any = false;
	s->state = REMAPPR_CTRL_AUTH_ESTABLISHED;
	return REMAPPR_CTRL_AUTH_OK;
}

bool remappr_control_auth_established(const struct remappr_control_auth *s)
{
	return s != NULL && s->state == REMAPPR_CTRL_AUTH_ESTABLISHED;
}

bool remappr_control_auth_active(const struct remappr_control_auth *s)
{
	return s != NULL && (s->state == REMAPPR_CTRL_AUTH_AWAIT_FINISH ||
			     s->state == REMAPPR_CTRL_AUTH_ESTABLISHED);
}

bool remappr_ctrl_owner_guard_blocks(const void *owner, const void *token,
				     bool active, bool is_handshake)
{
	/* Block only a handshake that would reset a live session owned by some
	 * OTHER transport; everything else (idle session, the owner's own
	 * handshake, any non-handshake frame) passes. */
	return is_handshake && active && owner != NULL && owner != token;
}

const void *remappr_ctrl_owner_after_dispatch(const void *owner,
					      const void *token, bool active,
					      bool is_handshake)
{
	if (!active) {
		return NULL; /* IDLE/FAILED: the session is unclaimed again */
	}
	if (is_handshake) {
		return token; /* a handshake claims the session for its transport */
	}
	return owner; /* a non-handshake frame never (re)claims ownership */
}

const uint8_t *remappr_control_auth_peer_pub(const struct remappr_control_auth *s)
{
	if (!remappr_control_auth_established(s)) {
		return NULL;
	}
	return s->host_pub;
}

int remappr_control_auth_open(struct remappr_control_auth *s,
			      const uint8_t *env, size_t env_len, uint8_t *out,
			      size_t out_cap, size_t *out_len)
{
	uint8_t nonce[CA_NONCE_LEN];
	uint32_t counter;
	size_t cipher_len;
	size_t plain_len;
	size_t n = 0;

	if (s == NULL || env == NULL || out == NULL || out_len == NULL) {
		return REMAPPR_CTRL_AUTH_EINVAL;
	}
	if (s->state != REMAPPR_CTRL_AUTH_ESTABLISHED) {
		return REMAPPR_CTRL_AUTH_ESTATE;
	}
	if (env_len < REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD) {
		return REMAPPR_CTRL_AUTH_EINVAL;
	}

	counter = rd_le32(env);
	/* Host counters start at 0 and strictly increase within the session, so
	 * the first accepted frame must be 0 and each later one must exceed the
	 * last. Pinning the first frame to 0 also stops a key-holding peer from
	 * jamming rx_last to a high value on frame one (counter-exhaustion DoS). */
	if (s->rx_any) {
		if (counter <= s->rx_last) {
			return REMAPPR_CTRL_AUTH_EREPLAY;
		}
	} else if (counter != 0U) {
		return REMAPPR_CTRL_AUTH_EREPLAY;
	}

	cipher_len = env_len - REMAPPR_CTRL_AUTH_CTR_LEN;
	plain_len = cipher_len - REMAPPR_CTRL_AUTH_TAG_LEN;
	if (out_cap < plain_len) {
		return REMAPPR_CTRL_AUTH_ENOSPC;
	}

	make_nonce(nonce, CA_DIR_HOST_TO_DEVICE, counter);

	if (remappr_crypto_aead_ccm_open(s->session_key,
					 REMAPPR_CTRL_AUTH_TAG_LEN, nonce,
					 CA_NONCE_LEN, env,
					 REMAPPR_CTRL_AUTH_CTR_LEN,
					 &env[REMAPPR_CTRL_AUTH_CTR_LEN],
					 cipher_len, out, out_cap,
					 &n) != REMAPPR_CRYPTO_OK) {
		return REMAPPR_CTRL_AUTH_EAUTH;
	}

	s->rx_last = counter;
	s->rx_any = true;
	*out_len = n;
	return REMAPPR_CTRL_AUTH_OK;
}

int remappr_control_auth_seal(struct remappr_control_auth *s,
			      const uint8_t *plain, size_t plain_len,
			      uint8_t *out, size_t out_cap, size_t *out_len)
{
	uint8_t nonce[CA_NONCE_LEN];
	size_t n = 0;

	if (s == NULL || plain == NULL || out == NULL || out_len == NULL) {
		return REMAPPR_CTRL_AUTH_EINVAL;
	}
	if (s->state != REMAPPR_CTRL_AUTH_ESTABLISHED) {
		return REMAPPR_CTRL_AUTH_ESTATE;
	}
	if (out_cap < plain_len + REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD) {
		return REMAPPR_CTRL_AUTH_ENOSPC;
	}
	/* Counter must stay strictly increasing; refuse to wrap (needs rekey). */
	if (s->tx_counter == UINT32_MAX) {
		return REMAPPR_CTRL_AUTH_ESTATE;
	}

	wr_le32(out, s->tx_counter);
	make_nonce(nonce, CA_DIR_DEVICE_TO_HOST, s->tx_counter);

	if (remappr_crypto_aead_ccm_seal(s->session_key,
					 REMAPPR_CTRL_AUTH_TAG_LEN, nonce,
					 CA_NONCE_LEN, out,
					 REMAPPR_CTRL_AUTH_CTR_LEN, plain,
					 plain_len,
					 &out[REMAPPR_CTRL_AUTH_CTR_LEN],
					 out_cap - REMAPPR_CTRL_AUTH_CTR_LEN,
					 &n) != REMAPPR_CRYPTO_OK) {
		return REMAPPR_CTRL_AUTH_ECRYPTO;
	}

	s->tx_counter++;
	*out_len = REMAPPR_CTRL_AUTH_CTR_LEN + n;
	return REMAPPR_CTRL_AUTH_OK;
}
