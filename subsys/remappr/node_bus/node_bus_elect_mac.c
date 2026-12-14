// pattern-check: skip — node_bus glue TU (keyed-MAC over control payloads), same
// split-TU idiom as node_bus_election.c/node_bus_roster.c; no GoF abstraction.
/*
 * Remappr node-bus — §6 election/roster message authentication (N5b).
 *
 * The election control plane (ELECTION_OFFER / ROLE_ANNOUNCE / MAIN_HANDOVER)
 * and the §5 roster snapshot (ROSTER_SYNC) decide which node is the cluster main
 * and rewrite every follower's view of it. Left unauthenticated, any node on the
 * wired bus could forge an offer and seize mastership. This TU appends an
 * HMAC-SHA256 tag (cluster PSK from TBL_CLUSTER_SEC, keyed via lib/crypto_core)
 * to those messages and verifies it on receipt.
 *
 * Policy (§6.4): enforcement keys off whether THIS node holds a PSK, not the
 * peer's advertised cap — a held-PSK node admits a control message to the FSM
 * only if its tag verifies, so an un-MAC'd or forged one is never authoritative
 * (its sender is a default election loser) yet the sender still follows the
 * authenticated winner. A cluster with no PSK provisioned runs unauthenticated
 * and the wire stays byte-identical to a pre-N5b build. Compiled only under
 * CONFIG_REMAPPR_NODE_BUS_ELECT_MAC.
 *
 * The tag covers (label ‖ type ‖ body): the frozen domain-separation label keeps
 * this key's MAC distinct from any other keyed use, and the CONTROL type byte
 * binds the tag to the message kind so a captured offer can't be replayed as a
 * different type. The body already carries the election epoch, so a stale-epoch
 * replay is rejected by the FSM's own epoch compare after the tag clears.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <errno.h>
#include <string.h>

#include <remappr/config_blob.h>
#include <remappr/crypto_core.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* Frozen domain-separation label so the cluster PSK's election/roster MAC can
 * never collide with any other keyed use of the same key. */
static const uint8_t NB_ELECT_MAC_LABEL[] = "remappr-elect-mac-v1";
#define NB_ELECT_MAC_LABEL_LEN (sizeof(NB_ELECT_MAC_LABEL) - 1U)

/* Compute the truncated HMAC tag over (label ‖ type ‖ body) with the cluster PSK.
 * @return 0 on success, -EACCES if no PSK is provisioned, -EINVAL for an
 * over-long body, -EIO on a crypto failure. (ENOKEY would read better, but it is
 * a GNU extension the ARM toolchain's newlib does not define — this file only
 * ever built on native_sim's glibc before.) */
static int nb_elect_mac_compute(uint8_t type, const uint8_t *body, uint16_t body_len,
				uint8_t out[REMAPPR_ELECT_MAC_LEN])
{
	uint8_t buf[NB_ELECT_MAC_LABEL_LEN + 1U + REMAPPR_CTRL_MAX_PAYLOAD];
	const uint8_t *psk = NULL;
	size_t off;

	if (body_len > REMAPPR_CTRL_MAX_PAYLOAD) {
		return -EINVAL;
	}
	if (!nb_cluster_psk_get(&psk)) {
		return -EACCES;
	}

	/* PSA import needs the crypto subsystem up; idempotent, cheap after first. */
	(void)remappr_crypto_init();

	memcpy(buf, NB_ELECT_MAC_LABEL, NB_ELECT_MAC_LABEL_LEN);
	off = NB_ELECT_MAC_LABEL_LEN;
	buf[off++] = type;
	if (body_len > 0U) {
		memcpy(&buf[off], body, body_len);
		off += body_len;
	}

	if (remappr_crypto_hmac_sha256(psk, REMAPPR_CLUSTER_PSK_LEN, buf, off, out,
				       REMAPPR_ELECT_MAC_LEN) != REMAPPR_CRYPTO_OK) {
		return -EIO;
	}
	return 0;
}

int nb_elect_mac_append(uint8_t type, uint8_t *payload, uint16_t *len, uint16_t cap)
{
	uint8_t tag[REMAPPR_ELECT_MAC_LEN];
	int rc;

	if (!nb_cluster_psk_get(NULL)) {
		return 0; /* unauthenticated cluster: send the bare message */
	}
	if ((uint32_t)*len + REMAPPR_ELECT_MAC_LEN > cap) {
		return -ENOMEM;
	}

	rc = nb_elect_mac_compute(type, payload, *len, tag);
	if (rc != 0) {
		LOG_WRN("elect MAC append failed (type %u, %d)", type, rc);
		return rc;
	}

	memcpy(&payload[*len], tag, REMAPPR_ELECT_MAC_LEN);
	*len = (uint16_t)(*len + REMAPPR_ELECT_MAC_LEN);
	return 0;
}

bool nb_elect_mac_ok(uint8_t type, const uint8_t *payload, uint16_t len)
{
	uint8_t tag[REMAPPR_ELECT_MAC_LEN];
	uint16_t body_len;

	if (!nb_cluster_psk_get(NULL)) {
		return true; /* unauthenticated cluster: accept as today */
	}
	if (payload == NULL || len < REMAPPR_ELECT_MAC_LEN) {
		return false; /* PSK held but no room for a tag: reject */
	}

	body_len = (uint16_t)(len - REMAPPR_ELECT_MAC_LEN);
	if (nb_elect_mac_compute(type, payload, body_len, tag) != 0) {
		return false;
	}
	/* Constant-time compare so a partial-match tag leaks no timing signal. */
	return remappr_crypto_ct_equal(tag, &payload[body_len], REMAPPR_ELECT_MAC_LEN);
}
