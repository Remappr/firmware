/*
 * Device-made cluster key (device JSON v2 F7, node.security.clusterKey "device").
 *
 * The coordinator makes the 16-byte cluster PSK with the PSA RNG at its first
 * member and keeps it in settings with an epoch. It sends it to each joined
 * child over a SEALED port only (the link encrypts and authenticates every
 * frame: ESB peer, BLE peer), unicast and never forwarded; a child stores it and
 * passes it on to its own sealed children. The key never reaches a config blob,
 * a host read or a cleartext wire.
 *
 * On any port (part 3) a node asks for it when a coordinator's beacon carries a
 * MAC it cannot check (keyless, or another key). A cleartext port (USART) has
 * no other way; a sealed one needs it when the push above was missed (the peer
 * was off, or had not joined yet) and both halves lead: CLUSTER_KEY_
 * REQ carries a fresh X25519 public key; the neighbour answers CLUSTER_KEY_SEALED
 * with its own fresh public key and the key sealed (AES-128-CCM, 16-byte tag)
 * under HKDF(ECDH). Both key pairs live for one exchange, so the nonce is fixed.
 * The later epoch wins (ckey_newer), whichever end is the coordinator.
 * A passive listener learns nothing; an active one on the wire at join time can
 * sit in the middle: trust on first use, like radio pairing (F7-Q4).
 *
 * Removing a member (F7-Q7, remappr_node_bus_request_rekey) makes a new key,
 * epoch + 1. Joined sealed children get it at once; any other sees the next
 * beacon fail its MAC and asks as above, holding its election until it has it.
 *
 * Every call runs on the node_bus thread (roster hooks, RX dispatch), or at
 * init before that thread starts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <zephyr/sys/byteorder.h>
#include <remappr/config_blob.h> /* REMAPPR_CLUSTER_PSK_LEN */
#include <remappr/crypto_core.h>
#include <remappr/node_bus.h>
#include <remappr/node_election.h>
#include <remappr/node_proto_msg.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

#define CKEY_SETTINGS "remappr/cluster/key"
#define CKEY_WIRE_INFO "remappr-ckey-wire v1"
#define CKEY_TAG_LEN   16U
#define CKEY_REASK_MS  2000U /* an unanswered request goes out again this often */
#define CKEY_HOLD_MS   3000U /* a follower waits this long for the key exchange */

BUILD_ASSERT(REMAPPR_CLUSTER_KEY_WIRE == 4U + REMAPPR_CLUSTER_PSK_LEN);

/* u32 epoch (LE) then the key: the settings record is the wire payload. */
static uint8_t ckey[REMAPPR_CLUSTER_KEY_WIRE];
static bool ckey_held;
static bool ckey_mismatch; /* a coordinator's beacon failed our key's MAC */
static uint32_t ckey_mismatch_ms;

static int ckey_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(ckey) &&
	    read_cb(cb_arg, ckey, sizeof(ckey)) == (ssize_t)sizeof(ckey)) {
		ckey_held = true;
	}
	return 0;
}

/* Hold @p rec (epoch + key): RAM, the node-bus MAC key, then flash. */
static void ckey_adopt(const uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE])
{
	memcpy(ckey, rec, sizeof(ckey));
	ckey_held = true;
	(void)remappr_node_bus_set_cluster_psk(&ckey[4], REMAPPR_CLUSTER_PSK_LEN);
	int rc = settings_save_one(CKEY_SETTINGS, ckey, sizeof(ckey));

	if (rc != 0) {
		LOG_WRN("cluster key not stored (%d); held until reboot", rc);
	}
}

void nb_ckey_init(void)
{
	(void)settings_subsys_init();
	(void)settings_load_subtree_direct(CKEY_SETTINGS, ckey_load_cb, NULL);
	if (ckey_held) {
		(void)remappr_node_bus_set_cluster_psk(&ckey[4], REMAPPR_CLUSTER_PSK_LEN);
		LOG_INF("cluster key epoch %u", sys_get_le32(ckey));
	}
}

/* Make and hold a fresh key at @p epoch. @return false without an RNG. */
static bool ckey_make(uint32_t epoch)
{
	uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE];

	sys_put_le32(epoch, rec);
	if (remappr_crypto_random(&rec[4], REMAPPR_CLUSTER_PSK_LEN) != 0) {
		LOG_ERR("cluster key: no RNG; key epoch %u not made", epoch);
		return false; /* never a predictable key */
	}
	ckey_adopt(rec);
	remappr_crypto_zeroize(rec, sizeof(rec));
	LOG_INF("cluster key made (epoch %u)", epoch);
	return true;
}

void nb_ckey_mint_if_none(void)
{
	/* An app-made key (CLUSTER_KEY_APP) comes from the app, never the RNG. */
	if (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE) && !ckey_held && nb_role_is_main()) {
		(void)ckey_make(1U);
	}
}

/* The key to every joined child on a sealed downstream port. */
static void ckey_send_down(void)
{
	for (size_t i = 0; i < NB_PORT_COUNT; i++) {
		struct nb_port *p = &nb_ports[i];

		if (p->dir != NB_DOWNSTREAM || p->link == NULL || !p->link->sealed ||
		    p->join.state != REMAPPR_JOIN_READY) {
			continue;
		}
		(void)nb_send_control(p, REMAPPR_PKT_CLUSTER_KEY, p->join.short_id,
				      ckey, sizeof(ckey));
	}
}

bool nb_ckey_rekey(void)
{
	if (!ckey_held || !nb_role_is_main() || !ckey_make(sys_get_le32(ckey) + 1U)) {
		return false;
	}
	ckey_send_down();
	return true;
}

/* ---- an app-made key (CLUSTER_KEY_APP): the config's, offered at load ---- */

static struct k_spinlock offer_lock;
static uint8_t offer_psk[REMAPPR_CLUSTER_PSK_LEN];
static bool offer_pending;
static bool offer_committed;

int remappr_node_bus_offer_cluster_key(const uint8_t psk[REMAPPR_CLUSTER_PSK_LEN],
				       bool committed)
{
	K_SPINLOCK(&offer_lock) {
		memcpy(offer_psk, psk, sizeof(offer_psk));
		offer_pending = true;
		offer_committed = committed;
	}
	k_sem_give(&nb_wake);
	return 0;
}

void nb_ckey_service_offer(void)
{
	uint8_t psk[REMAPPR_CLUSTER_PSK_LEN];
	bool pending = false, committed = false;
	const bool main = nb_role_is_main();

	/* Only the coordinator takes its config's key. A boot-time offer waits
	 * for this node's election to settle (it may become the coordinator
	 * later); a commit to a node that is not the coordinator is dropped. */
	K_SPINLOCK(&offer_lock) {
		pending = offer_pending && (main || offer_committed);
		committed = offer_committed;
		memcpy(psk, offer_psk, sizeof(psk));
		if (pending) {
			remappr_crypto_zeroize(offer_psk, sizeof(offer_psk));
			offer_pending = false;
		}
	}
	/* A commit the app just made turns the key when it differs; at boot the
	 * config only seeds a node with none, so an old coordinator back on the
	 * bus does not roll a newer key back. */
	if (pending && main &&
	    (!ckey_held ||
	     (committed && memcmp(psk, &ckey[4], REMAPPR_CLUSTER_PSK_LEN) != 0))) {
		uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE];

		sys_put_le32(ckey_held ? sys_get_le32(ckey) + 1U : 1U, rec);
		memcpy(&rec[4], psk, REMAPPR_CLUSTER_PSK_LEN);
		ckey_adopt(rec);
		remappr_crypto_zeroize(rec, sizeof(rec));
		LOG_INF("cluster key from the app (epoch %u)", sys_get_le32(ckey));
		ckey_send_down();
		nb_roster_publish(); /* its MAC tells a stale wired member to ask */
	}
	remappr_crypto_zeroize(psk, sizeof(psk));
}

bool nb_ckey_held(void)
{
	return ckey_held;
}

void nb_ckey_send_all(void)
{
	if (ckey_held && nb_role_is_main()) {
		ckey_send_down();
	}
}

/* Which of two keys a cluster keeps: the later epoch, then the larger key, so
 * both ends of a mismatch pick the same one whoever asks. */
static bool ckey_newer(const uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE])
{
	const uint32_t theirs = sys_get_le32(rec), ours = sys_get_le32(ckey);

	return !ckey_held || theirs > ours ||
	       (theirs == ours && memcmp(&rec[4], &ckey[4], REMAPPR_CLUSTER_PSK_LEN) > 0);
}

void nb_ckey_on_xfer(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	/* Only from our parent, and only on a link that sealed the frame: a
	 * cleartext port must never be a way to set (or learn) the key. */
	if (len != REMAPPR_CLUSTER_KEY_WIRE || p->dir != NB_UPSTREAM || p->link == NULL ||
	    !p->link->sealed) {
		return;
	}
	if (!ckey_newer(payload)) {
		return; /* ours already, or an old coordinator is back: it asks us */
	}
	ckey_adopt(payload);
	LOG_INF("cluster key epoch %u from parent", sys_get_le32(ckey));
	ckey_send_down(); /* a relay passes it to its own sealed children */
}

/* ---- part 3: the exchange a node asks for (any link) ---------------------- */

static psa_key_id_t ckey_req_priv = PSA_KEY_ID_NULL; /* our pending request */
static uint8_t ckey_req_pub[REMAPPR_CLUSTER_KEY_REQ_WIRE];
static uint32_t ckey_req_ms;
static bool ckey_req_sent;

/* The AES-128-CCM key both ends derive: HKDF(ECDH), salted with the asking
 * node's public key (child) then the answering one's (parent), so it binds this
 * one exchange. */
static int ckey_wire_key(psa_key_id_t priv, const uint8_t peer_pub[32],
			 const uint8_t child_pub[32], const uint8_t parent_pub[32],
			 psa_key_id_t *aes)
{
	uint8_t salt[64];
	uint8_t k[REMAPPR_CRYPTO_AES128_KEY_LEN];

	memcpy(salt, child_pub, 32);
	memcpy(&salt[32], parent_pub, 32);
	int rc = remappr_crypto_ecdh_hkdf(priv, peer_pub, salt, sizeof(salt),
					  CKEY_WIRE_INFO, k, sizeof(k));

	if (rc == 0) {
		rc = remappr_crypto_import_aes128_ccm(k, CKEY_TAG_LEN, aes);
	}
	remappr_crypto_zeroize(k, sizeof(k));
	return rc;
}

/* Ask the neighbour on @p p for its key. An unanswered request is sent again
 * with the same public key: a new key pair costs the thread a scalar mult. */
static void ckey_ask(struct nb_port *p, uint32_t now)
{
	if (p->link == NULL ||
	    (ckey_req_sent && (uint32_t)(now - ckey_req_ms) < CKEY_REASK_MS)) {
		return;
	}
	if (ckey_req_priv == PSA_KEY_ID_NULL &&
	    (remappr_crypto_gen_x25519(&ckey_req_priv) != 0 ||
	     remappr_crypto_export_x25519_public(ckey_req_priv, ckey_req_pub) != 0)) {
		remappr_crypto_destroy_key(ckey_req_priv);
		ckey_req_priv = PSA_KEY_ID_NULL;
		return;
	}
	ckey_req_sent = true;
	ckey_req_ms = now;
	(void)nb_send_control(p, REMAPPR_PKT_CLUSTER_KEY_REQ, NB_MY_NODE_ID,
			      ckey_req_pub, sizeof(ckey_req_pub));
}

void nb_ckey_on_beacon(struct nb_port *p, uint16_t len, bool mac_ok, uint32_t now)
{
	if (len != REMAPPR_BEACON_WIRE + REMAPPR_ELECT_MAC_LEN) {
		return; /* no MAC: a keyless coordinator, which asks us */
	}
	if (ckey_held && mac_ok) {
		ckey_mismatch = false;
		return;
	}
	if (ckey_held && !ckey_mismatch) {
		ckey_mismatch = true;
		ckey_mismatch_ms = now;
	}
	/* Whatever our role: two halves that differ both end up coordinator. */
	ckey_ask(p, now);
}

bool nb_ckey_hold_election(uint32_t now)
{
	return ckey_mismatch && (uint32_t)(now - ckey_mismatch_ms) < CKEY_HOLD_MS;
}

void nb_ckey_on_req(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	psa_key_id_t priv = PSA_KEY_ID_NULL;
	psa_key_id_t aes = PSA_KEY_ID_NULL;
	uint8_t out[REMAPPR_CLUSTER_KEY_SEALED_WIRE];
	static const uint8_t nonce[13]; /* fresh keys per exchange: fixed nonce */
	const uint8_t aad = REMAPPR_PKT_CLUSTER_KEY_SEALED;
	size_t n = 0;

	/* Either neighbour may ask, joined or not: with different keys they agree on
	 * no coordinator, and so may never join. */
	if (!ckey_held || len != REMAPPR_CLUSTER_KEY_REQ_WIRE || p->link == NULL) {
		return;
	}
	if (remappr_crypto_gen_x25519(&priv) == 0 &&
	    remappr_crypto_export_x25519_public(priv, out) == 0 &&
	    ckey_wire_key(priv, payload, payload, out, &aes) == 0 &&
	    remappr_crypto_aead_ccm_seal(aes, CKEY_TAG_LEN, nonce, sizeof(nonce), &aad, 1U,
					 ckey, sizeof(ckey), &out[32], sizeof(out) - 32U,
					 &n) == 0 &&
	    n == REMAPPR_CLUSTER_KEY_WIRE + CKEY_TAG_LEN) {
		(void)nb_send_control(p, REMAPPR_PKT_CLUSTER_KEY_SEALED, p->join.short_id,
				      out, sizeof(out));
	}
	remappr_crypto_destroy_key(aes);
	remappr_crypto_destroy_key(priv);
}

void nb_ckey_on_sealed(struct nb_port *p, const uint8_t *payload, uint16_t len)
{
	psa_key_id_t aes = PSA_KEY_ID_NULL;
	uint8_t rec[REMAPPR_CLUSTER_KEY_WIRE];
	static const uint8_t nonce[13];
	const uint8_t aad = REMAPPR_PKT_CLUSTER_KEY_SEALED;
	size_t n = 0;

	/* Only the answer to our own pending request. */
	if (len != REMAPPR_CLUSTER_KEY_SEALED_WIRE || p->link == NULL ||
	    ckey_req_priv == PSA_KEY_ID_NULL) {
		return;
	}
	int rc = ckey_wire_key(ckey_req_priv, payload, ckey_req_pub, payload, &aes);

	if (rc == 0) {
		rc = remappr_crypto_aead_ccm_open(aes, CKEY_TAG_LEN, nonce, sizeof(nonce),
						  &aad, 1U, &payload[32], len - 32U, rec,
						  sizeof(rec), &n);
	}
	remappr_crypto_destroy_key(aes);
	if (rc != 0 || n != sizeof(rec)) {
		LOG_WRN("%s: cluster key did not open (%d)", p->name, rc);
		return;
	}
	remappr_crypto_destroy_key(ckey_req_priv); /* one exchange per key pair */
	ckey_req_priv = PSA_KEY_ID_NULL;
	if (ckey_newer(rec)) { /* else the neighbour takes ours, by asking */
		ckey_adopt(rec);
		ckey_req_sent = false; /* the next turn may ask at once */
		LOG_INF("cluster key epoch %u from %s (asked)", sys_get_le32(ckey), p->name);
		ckey_send_down();
	}
	remappr_crypto_zeroize(rec, sizeof(rec));
}

void nb_ckey_forget(void)
{
	remappr_crypto_destroy_key(ckey_req_priv);
	ckey_req_priv = PSA_KEY_ID_NULL;
	ckey_req_sent = false;
	ckey_held = false;
	ckey_mismatch = false;
	remappr_crypto_zeroize(ckey, sizeof(ckey));
	int rc = settings_delete(CKEY_SETTINGS);

	if (rc != 0 && rc != -ENOENT) {
		LOG_WRN("cluster key not deleted (%d)", rc);
	}
}

#if defined(CONFIG_ZTEST)
/* Test only: forget the key in RAM (flash untouched), as on a fresh child. */
void nb_ckey_test_forget(void)
{
	ckey_held = false;
	ckey_mismatch = false;
	ckey_req_sent = false;
	memset(ckey, 0, sizeof(ckey));
}
#endif
