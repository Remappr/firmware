/*
 * Pairing FSMs (§17): X25519 ECDH + HKDF-SHA256 -> LTK, with mutual
 * transcript-confirm tags. TOFU — the button-press window and RSSI gate are
 * glue policy. Wire layouts per the header; byte-exact little-endian,
 * field-by-field (§12 rule).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "radio_crypto_internal.h"

#include <string.h>

/* Highest common version of two [min,max] ranges, or 0 (§36). */
static uint16_t negotiate(uint16_t amin, uint16_t amax,
			  uint16_t bmin, uint16_t bmax)
{
	uint16_t lo = (amin > bmin) ? amin : bmin;
	uint16_t hi = (amax < bmax) ? amax : bmax;

	return (lo <= hi && hi > 0U) ? hi : 0U;
}

static int confirm_tag(const uint8_t ltk[REMAPPR_RADIO_LTK_LEN],
		       const uint8_t transcript[RC_TRANSCRIPT_HASH_LEN],
		       const char *info, uint8_t tag[REMAPPR_PAIR_TAG_LEN])
{
	return rc_hkdf(ltk, REMAPPR_RADIO_LTK_LEN, transcript,
		       RC_TRANSCRIPT_HASH_LEN, info, tag,
		       REMAPPR_PAIR_TAG_LEN);
}

static bool link_valid(const struct remappr_pair_link *link)
{
	return link->pipe >= REMAPPR_RADIO_PIPE_FIRST &&
	       link->pipe <= REMAPPR_RADIO_PIPE_LAST;
}

/* ---- device side ----------------------------------------------------------- */

void remappr_pair_dev_reset(struct remappr_pair_dev *p)
{
	if (p->ecdh_key != PSA_KEY_ID_NULL) {
		psa_destroy_key(p->ecdh_key);
	}
	rc_zeroize(p, sizeof(*p));
	p->state = REMAPPR_PAIR_DEV_IDLE;
}

/* The device types a node may pair as: keyboard, mouse, config tool and
 * joystick (input-layout plan §7). NONE and anything newer are refused. */
static bool pairable_type(uint8_t device_type)
{
	return device_type >= REMAPPR_RADIO_DEV_KEYBOARD &&
	       device_type <= REMAPPR_RADIO_DEV_JOYSTICK;
}

int remappr_pair_dev_start(struct remappr_pair_dev *p, uint8_t device_type,
			   uint16_t proto_min, uint16_t proto_max,
			   const uint8_t *device_id, uint8_t node_role,
			   uint8_t *out, size_t out_cap)
{
	if (p == NULL || out == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	if (!pairable_type(device_type) || proto_min > proto_max ||
	    proto_min == 0U) {
		return REMAPPR_RC_EINVAL;
	}
	if (out_cap < REMAPPR_PAIR_REQ_LEN) {
		return REMAPPR_RC_ENOSPC;
	}
	if (rc_psa_ready() != REMAPPR_RC_OK) {
		return REMAPPR_RC_ECRYPTO;
	}

	/* Reset, not memset: destroys any ephemeral key a prior exchange left
	 * behind (FAILED / mid-handshake) instead of leaking its PSA slot. */
	remappr_pair_dev_reset(p);
	if (rc_gen_x25519(&p->ecdh_key) != REMAPPR_RC_OK) {
		return REMAPPR_RC_ECRYPTO;
	}

	uint8_t pub[REMAPPR_PAIR_PUBKEY_LEN];

	if (rc_export_pub(p->ecdh_key, pub) != REMAPPR_RC_OK) {
		remappr_pair_dev_reset(p);
		return REMAPPR_RC_ECRYPTO;
	}

	p->proto_min = proto_min;
	p->proto_max = proto_max;
	p->device_type = device_type;
	p->node_role = node_role;

	p->req[0] = REMAPPR_PAIR_OP_REQ;
	p->req[1] = (uint8_t)(proto_min & 0xFFU);
	p->req[2] = (uint8_t)(proto_min >> 8);
	p->req[3] = (uint8_t)(proto_max & 0xFFU);
	p->req[4] = (uint8_t)(proto_max >> 8);
	p->req[5] = device_type;
	memcpy(&p->req[6], pub, REMAPPR_PAIR_PUBKEY_LEN);
	/* device_id tail (v2). NULL leaves it zero (memset above) = "unknown", so
	 * the dongle cannot reuse a pipe and falls back to first-free allocation. */
	if (device_id != NULL) {
		memcpy(&p->req[6 + REMAPPR_PAIR_PUBKEY_LEN], device_id,
		       REMAPPR_PAIR_DEVICE_ID_LEN);
	}
	/* node_role tail (v3): the node's election-role low byte (§5) so the dongle
	 * knows which node is the topology master. 0 = unknown/idle. */
	p->req[REMAPPR_PAIR_NODE_ROLE_OFF] = node_role;

	memcpy(out, p->req, REMAPPR_PAIR_REQ_LEN);
	p->state = REMAPPR_PAIR_DEV_WAIT_RSP;
	return REMAPPR_PAIR_REQ_LEN;
}

int remappr_pair_dev_handle_rsp(struct remappr_pair_dev *p,
				const uint8_t *rsp, size_t rsp_len,
				uint8_t *out, size_t out_cap)
{
	if (p == NULL || rsp == NULL || out == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	if (p->state != REMAPPR_PAIR_DEV_WAIT_RSP) {
		return REMAPPR_RC_ESTATE;
	}
	if (rsp_len != REMAPPR_PAIR_RSP_LEN || rsp[0] != REMAPPR_PAIR_OP_RSP) {
		return REMAPPR_RC_EBADOP;
	}
	if (out_cap < REMAPPR_PAIR_CONFIRM_LEN) {
		return REMAPPR_RC_ENOSPC;
	}

	uint16_t version = (uint16_t)rsp[1] | ((uint16_t)rsp[2] << 8);

	if (version < p->proto_min || version > p->proto_max) {
		/* Never half-pair (§36). */
		p->state = REMAPPR_PAIR_DEV_FAILED;
		return REMAPPR_RC_EVERSION;
	}

	struct remappr_pair_link link = {
		.pipe = rsp[3],
		.addr_prefix = rsp[8],
	};

	memcpy(link.addr_base, &rsp[4], REMAPPR_PAIR_ADDR_LEN);
	if (!link_valid(&link)) {
		p->state = REMAPPR_PAIR_DEV_FAILED;
		return REMAPPR_RC_EINVAL;
	}

	memcpy(p->rsp, rsp, REMAPPR_PAIR_RSP_LEN);

	uint8_t transcript[RC_TRANSCRIPT_HASH_LEN];

	if (rc_transcript_hash(p->req, REMAPPR_PAIR_REQ_LEN, p->rsp,
			       REMAPPR_PAIR_RSP_LEN,
			       transcript) != REMAPPR_RC_OK ||
	    rc_derive_ltk(p->ecdh_key, &rsp[9], transcript,
			  p->ltk) != REMAPPR_RC_OK) {
		p->state = REMAPPR_PAIR_DEV_FAILED;
		return REMAPPR_RC_ECRYPTO;
	}

	uint8_t tag[REMAPPR_PAIR_TAG_LEN];

	if (confirm_tag(p->ltk, transcript, RC_INFO_CONFIRM_DEV,
			tag) != REMAPPR_RC_OK) {
		p->state = REMAPPR_PAIR_DEV_FAILED;
		return REMAPPR_RC_ECRYPTO;
	}

	p->version = version;
	p->link = link;

	out[0] = REMAPPR_PAIR_OP_CONFIRM;
	memcpy(&out[1], tag, REMAPPR_PAIR_TAG_LEN);
	p->state = REMAPPR_PAIR_DEV_WAIT_DONE;
	return REMAPPR_PAIR_CONFIRM_LEN;
}

int remappr_pair_dev_handle_done(struct remappr_pair_dev *p,
				 const uint8_t *done, size_t done_len)
{
	if (p == NULL || done == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	if (p->state != REMAPPR_PAIR_DEV_WAIT_DONE) {
		return REMAPPR_RC_ESTATE;
	}
	if (done_len != REMAPPR_PAIR_DONE_LEN ||
	    done[0] != REMAPPR_PAIR_OP_DONE) {
		return REMAPPR_RC_EBADOP;
	}

	uint8_t transcript[RC_TRANSCRIPT_HASH_LEN];
	uint8_t expect[REMAPPR_PAIR_TAG_LEN];

	if (rc_transcript_hash(p->req, REMAPPR_PAIR_REQ_LEN, p->rsp,
			       REMAPPR_PAIR_RSP_LEN,
			       transcript) != REMAPPR_RC_OK ||
	    confirm_tag(p->ltk, transcript, RC_INFO_CONFIRM_DGL,
			expect) != REMAPPR_RC_OK) {
		p->state = REMAPPR_PAIR_DEV_FAILED;
		return REMAPPR_RC_ECRYPTO;
	}
	if (!rc_ct_equal(&done[1], expect, REMAPPR_PAIR_TAG_LEN)) {
		p->state = REMAPPR_PAIR_DEV_FAILED;
		return REMAPPR_RC_EAUTH;
	}

	/* The ephemeral key has served its purpose. */
	psa_destroy_key(p->ecdh_key);
	p->ecdh_key = PSA_KEY_ID_NULL;
	p->state = REMAPPR_PAIR_DEV_PAIRED;
	return REMAPPR_RC_OK;
}

/* ---- dongle side ------------------------------------------------------------ */

void remappr_pair_dgl_reset(struct remappr_pair_dgl *p)
{
	if (p->ecdh_key != PSA_KEY_ID_NULL) {
		psa_destroy_key(p->ecdh_key);
	}
	rc_zeroize(p, sizeof(*p));
	p->state = REMAPPR_PAIR_DGL_IDLE;
}

int remappr_pair_dgl_handle_req(struct remappr_pair_dgl *p,
				uint16_t proto_min, uint16_t proto_max,
				const struct remappr_pair_link *link,
				const uint8_t *req, size_t req_len,
				uint8_t *out, size_t out_cap)
{
	if (p == NULL || link == NULL || req == NULL || out == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	/* Accept the v3 REQ (45 B, + node_role), the v2 REQ (44 B, device_id only)
	 * and the pre-v2 REQ (38 B) for back-compat: an older node still pairs
	 * against a new dongle, just without the newer tails. The transcript is
	 * hashed at the actual length so both ends agree (see p->req_len below). */
	if ((req_len != REMAPPR_PAIR_REQ_LEN &&
	     req_len != REMAPPR_PAIR_REQ_LEN_V2 &&
	     req_len != REMAPPR_PAIR_REQ_LEN_LEGACY) ||
	    req[0] != REMAPPR_PAIR_OP_REQ) {
		return REMAPPR_RC_EBADOP;
	}
	if (!link_valid(link) || proto_min > proto_max || proto_min == 0U) {
		return REMAPPR_RC_EINVAL;
	}
	if (out_cap < REMAPPR_PAIR_RSP_LEN) {
		return REMAPPR_RC_ENOSPC;
	}

	uint8_t device_type = req[5];

	if (!pairable_type(device_type)) {
		return REMAPPR_RC_EINVAL;
	}

	uint16_t rmin = (uint16_t)req[1] | ((uint16_t)req[2] << 8);
	uint16_t rmax = (uint16_t)req[3] | ((uint16_t)req[4] << 8);
	uint16_t version = negotiate(proto_min, proto_max, rmin, rmax);

	if (version == 0U) {
		p->state = REMAPPR_PAIR_DGL_FAILED;
		return REMAPPR_RC_EVERSION;
	}

	if (rc_psa_ready() != REMAPPR_RC_OK) {
		return REMAPPR_RC_ECRYPTO;
	}

	/* Reset, not memset: a prior exchange's ephemeral key is destroyed. */
	remappr_pair_dgl_reset(p);
	if (rc_gen_x25519(&p->ecdh_key) != REMAPPR_RC_OK) {
		return REMAPPR_RC_ECRYPTO;
	}

	uint8_t pub[REMAPPR_PAIR_PUBKEY_LEN];

	if (rc_export_pub(p->ecdh_key, pub) != REMAPPR_RC_OK) {
		remappr_pair_dgl_reset(p);
		return REMAPPR_RC_ECRYPTO;
	}

	p->proto_min = proto_min;
	p->proto_max = proto_max;
	p->version = version;
	p->device_type = device_type;
	p->link = *link;
	p->req_len = (uint8_t)req_len;
	memcpy(p->req, req, req_len);
	/* v2+ REQ carries the node's stable device_id tail; a legacy REQ does not, so
	 * it stays all-zero (memset above) = "unknown" and never matches a stored
	 * bond on re-pair. */
	if (req_len >= REMAPPR_PAIR_REQ_LEN_V2) {
		memcpy(p->device_id, &req[6 + REMAPPR_PAIR_PUBKEY_LEN],
		       REMAPPR_PAIR_DEVICE_ID_LEN);
	}
	/* v3 REQ appends the node's election-role low byte (§5); older REQs leave it
	 * 0 = unknown (the dongle then reports no master for this node). */
	if (req_len == REMAPPR_PAIR_REQ_LEN) {
		p->node_role = req[REMAPPR_PAIR_NODE_ROLE_OFF];
	}

	p->rsp[0] = REMAPPR_PAIR_OP_RSP;
	p->rsp[1] = (uint8_t)(version & 0xFFU);
	p->rsp[2] = (uint8_t)(version >> 8);
	p->rsp[3] = link->pipe;
	memcpy(&p->rsp[4], link->addr_base, REMAPPR_PAIR_ADDR_LEN);
	p->rsp[8] = link->addr_prefix;
	memcpy(&p->rsp[9], pub, REMAPPR_PAIR_PUBKEY_LEN);

	uint8_t transcript[RC_TRANSCRIPT_HASH_LEN];

	if (rc_transcript_hash(p->req, p->req_len, p->rsp,
			       REMAPPR_PAIR_RSP_LEN,
			       transcript) != REMAPPR_RC_OK ||
	    rc_derive_ltk(p->ecdh_key, &p->req[6], transcript,
			  p->ltk) != REMAPPR_RC_OK) {
		remappr_pair_dgl_reset(p);
		return REMAPPR_RC_ECRYPTO;
	}

	memcpy(out, p->rsp, REMAPPR_PAIR_RSP_LEN);
	p->state = REMAPPR_PAIR_DGL_WAIT_CONFIRM;
	return REMAPPR_PAIR_RSP_LEN;
}

int remappr_pair_dgl_handle_confirm(struct remappr_pair_dgl *p,
				    const uint8_t *confirm, size_t confirm_len,
				    uint8_t *out, size_t out_cap)
{
	if (p == NULL || confirm == NULL || out == NULL) {
		return REMAPPR_RC_EINVAL;
	}

	/* Idempotent close: accept a CONFIRM both when first awaited and when
	 * already PAIRED. A lost PAIR_DONE makes the device re-send its CONFIRM,
	 * so we must re-emit the same DONE (the transcript, LTK and req/rsp all
	 * survive in @p, so the tags recompute identically) instead of failing
	 * on the now-PAIRED state and stranding the device in WAIT_DONE. */
	bool replay = (p->state == REMAPPR_PAIR_DGL_PAIRED);

	if (p->state != REMAPPR_PAIR_DGL_WAIT_CONFIRM && !replay) {
		return REMAPPR_RC_ESTATE;
	}
	if (confirm_len != REMAPPR_PAIR_CONFIRM_LEN ||
	    confirm[0] != REMAPPR_PAIR_OP_CONFIRM) {
		return REMAPPR_RC_EBADOP;
	}
	if (out_cap < REMAPPR_PAIR_DONE_LEN) {
		return REMAPPR_RC_ENOSPC;
	}

	uint8_t transcript[RC_TRANSCRIPT_HASH_LEN];
	uint8_t expect[REMAPPR_PAIR_TAG_LEN];

	if (rc_transcript_hash(p->req, p->req_len, p->rsp,
			       REMAPPR_PAIR_RSP_LEN,
			       transcript) != REMAPPR_RC_OK ||
	    confirm_tag(p->ltk, transcript, RC_INFO_CONFIRM_DEV,
			expect) != REMAPPR_RC_OK) {
		/* A stray/corrupt CONFIRM must not knock an already-PAIRED FSM
		 * out of its DONE-replay state — only fail a fresh exchange. */
		if (!replay) {
			p->state = REMAPPR_PAIR_DGL_FAILED;
		}
		return REMAPPR_RC_ECRYPTO;
	}
	if (!rc_ct_equal(&confirm[1], expect, REMAPPR_PAIR_TAG_LEN)) {
		if (!replay) {
			p->state = REMAPPR_PAIR_DGL_FAILED;
		}
		return REMAPPR_RC_EAUTH;
	}

	uint8_t tag[REMAPPR_PAIR_TAG_LEN];

	if (confirm_tag(p->ltk, transcript, RC_INFO_CONFIRM_DGL,
			tag) != REMAPPR_RC_OK) {
		if (!replay) {
			p->state = REMAPPR_PAIR_DGL_FAILED;
		}
		return REMAPPR_RC_ECRYPTO;
	}

	out[0] = REMAPPR_PAIR_OP_DONE;
	memcpy(&out[1], tag, REMAPPR_PAIR_TAG_LEN);

	/* The ephemeral key has served its purpose (already gone on a replay). */
	if (p->ecdh_key != PSA_KEY_ID_NULL) {
		psa_destroy_key(p->ecdh_key);
		p->ecdh_key = PSA_KEY_ID_NULL;
	}
	p->state = REMAPPR_PAIR_DGL_PAIRED;
	return REMAPPR_PAIR_DONE_LEN;
}
