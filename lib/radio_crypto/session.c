/*
 * Session layer (§17): per-boot keys from the LTK + fresh salts, AES-128-CCM
 * with the 40-bit-counter nonce, strict-increase replay, the MIC-failure
 * rate limit and the 2^24 rekey threshold.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "radio_crypto_internal.h"

#include <remappr/crypto_core.h>

#include <string.h>

/* CCM nonce: { direction u8 | counter LE 5 B | zero padding } = 13 bytes. */
#define RC_NONCE_LEN   13U
#define RC_COUNTER_MASK 0xFFFFFFFFFFULL /* 40 bits */

static const char *const class_info[2] = {
	[REMAPPR_SESSION_INPUT] = RC_INFO_KEY_INPUT,
	[REMAPPR_SESSION_CTRL] = RC_INFO_KEY_CTRL,
};

static uint8_t class_tag_len(enum remappr_session_class cls)
{
	return (cls == REMAPPR_SESSION_INPUT) ? REMAPPR_RADIO_MIC_INPUT
					      : REMAPPR_RADIO_MIC_CTRL;
}

static void make_nonce(uint8_t nonce[RC_NONCE_LEN], uint8_t direction,
		       uint64_t counter)
{
	memset(nonce, 0, RC_NONCE_LEN);
	nonce[0] = direction;
	for (int i = 0; i < 5; i++) {
		nonce[1 + i] = (uint8_t)((counter >> (8 * i)) & 0xFFU);
	}
}

static int derive_keys(struct remappr_session *s,
		       const uint8_t ltk[REMAPPR_RADIO_LTK_LEN],
		       const uint8_t salt_dev[REMAPPR_PAIR_SALT_LEN],
		       const uint8_t salt_dgl[REMAPPR_PAIR_SALT_LEN])
{
	uint8_t salt[2 * REMAPPR_PAIR_SALT_LEN];

	memcpy(&salt[0], salt_dev, REMAPPR_PAIR_SALT_LEN);
	memcpy(&salt[REMAPPR_PAIR_SALT_LEN], salt_dgl, REMAPPR_PAIR_SALT_LEN);

	for (int cls = 0; cls < 2; cls++) {
		uint8_t raw[REMAPPR_RADIO_LTK_LEN];

		if (rc_hkdf(ltk, REMAPPR_RADIO_LTK_LEN, salt, sizeof(salt),
			    class_info[cls], raw,
			    sizeof(raw)) != REMAPPR_RC_OK) {
			return REMAPPR_RC_ECRYPTO;
		}

		int ist = remappr_crypto_import_aes128_ccm(
			raw, class_tag_len((enum remappr_session_class)cls),
			&s->key[cls]);

		rc_zeroize(raw, sizeof(raw));
		if (ist != REMAPPR_CRYPTO_OK) {
			return REMAPPR_RC_ECRYPTO;
		}
	}
	return REMAPPR_RC_OK;
}

void remappr_session_reset(struct remappr_session *s)
{
	for (int cls = 0; cls < 2; cls++) {
		if (s->key[cls] != PSA_KEY_ID_NULL) {
			psa_destroy_key(s->key[cls]);
		}
	}
	rc_zeroize(s, sizeof(*s));
}

int remappr_session_dev_start(struct remappr_session *s,
			      uint8_t *out, size_t out_cap)
{
	if (s == NULL || out == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	if (out_cap < REMAPPR_SESSION_REQ_LEN) {
		return REMAPPR_RC_ENOSPC;
	}

	/* A new resume replaces any prior session outright (§17). */
	remappr_session_reset(s);

	if (rc_psa_ready() != REMAPPR_RC_OK ||
	    psa_generate_random(s->salt_dev,
				REMAPPR_PAIR_SALT_LEN) != PSA_SUCCESS) {
		return REMAPPR_RC_ECRYPTO;
	}

	s->role = REMAPPR_SESSION_DEVICE;
	s->awaiting_rsp = true;

	out[0] = REMAPPR_PAIR_OP_SESSION_REQ;
	memcpy(&out[1], s->salt_dev, REMAPPR_PAIR_SALT_LEN);
	return REMAPPR_SESSION_REQ_LEN;
}

int remappr_session_dev_complete(struct remappr_session *s,
				 const uint8_t ltk[REMAPPR_RADIO_LTK_LEN],
				 const uint8_t *rsp, size_t rsp_len)
{
	if (s == NULL || ltk == NULL || rsp == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	if (!s->awaiting_rsp) {
		return REMAPPR_RC_ESTATE;
	}
	if (rsp_len != REMAPPR_SESSION_RSP_LEN ||
	    rsp[0] != REMAPPR_PAIR_OP_SESSION_RSP) {
		return REMAPPR_RC_EBADOP;
	}

	int err = derive_keys(s, ltk, s->salt_dev, &rsp[1]);

	if (err != REMAPPR_RC_OK) {
		remappr_session_reset(s);
		return err;
	}

	s->role = REMAPPR_SESSION_DEVICE;
	s->awaiting_rsp = false;
	memset(s->dir, 0, sizeof(s->dir));
	memset(s->rx_any, 0, sizeof(s->rx_any));
	memset(s->mic_run, 0, sizeof(s->mic_run));
	s->mic_fail_count = 0U;
	s->mic_window_open = false;
	s->established = true;
	return REMAPPR_RC_OK;
}

int remappr_session_dgl_handle_req(struct remappr_session *s,
				   const uint8_t ltk[REMAPPR_RADIO_LTK_LEN],
				   const uint8_t *req, size_t req_len,
				   uint8_t *out, size_t out_cap)
{
	if (s == NULL || ltk == NULL || req == NULL || out == NULL) {
		return REMAPPR_RC_EINVAL;
	}
	if (req_len != REMAPPR_SESSION_REQ_LEN ||
	    req[0] != REMAPPR_PAIR_OP_SESSION_REQ) {
		return REMAPPR_RC_EBADOP;
	}
	if (out_cap < REMAPPR_SESSION_RSP_LEN) {
		return REMAPPR_RC_ENOSPC;
	}

	/* The device re-sends the SAME REQ when our RSP is late or lost. If this
	 * one made the live session, answer it again and keep the keys: the device
	 * may already be on them (the first RSP arrived after it re-sent), and
	 * re-keying here would leave the two sides on different keys. A new resume
	 * draws a new device salt, so it still replaces the session. */
	if (s->established && s->role == REMAPPR_SESSION_DONGLE &&
	    memcmp(&req[1], s->salt_dev, REMAPPR_PAIR_SALT_LEN) == 0) {
		out[0] = REMAPPR_PAIR_OP_SESSION_RSP;
		memcpy(&out[1], s->salt_dgl, REMAPPR_PAIR_SALT_LEN);
		return REMAPPR_SESSION_RSP_LEN;
	}

	uint8_t salt_dgl[REMAPPR_PAIR_SALT_LEN];

	if (rc_psa_ready() != REMAPPR_RC_OK ||
	    psa_generate_random(salt_dgl,
				REMAPPR_PAIR_SALT_LEN) != PSA_SUCCESS) {
		return REMAPPR_RC_ECRYPTO;
	}

	/* A resume replaces any prior session for this device outright —
	 * that is the point (reboot = new keys, §17). */
	remappr_session_reset(s);

	int err = derive_keys(s, ltk, &req[1], salt_dgl);

	if (err != REMAPPR_RC_OK) {
		remappr_session_reset(s);
		return err;
	}

	s->role = REMAPPR_SESSION_DONGLE;
	s->established = true;
	memcpy(s->salt_dev, &req[1], REMAPPR_PAIR_SALT_LEN);
	memcpy(s->salt_dgl, salt_dgl, REMAPPR_PAIR_SALT_LEN);

	out[0] = REMAPPR_PAIR_OP_SESSION_RSP;
	memcpy(&out[1], salt_dgl, REMAPPR_PAIR_SALT_LEN);
	return REMAPPR_SESSION_RSP_LEN;
}

/* Both classes carry the 2-byte header as AAD — type and seq are
 * authenticated even though they ride in clear. */

int remappr_session_seal(struct remappr_session *s,
			 enum remappr_session_class cls,
			 uint8_t *pkt, size_t pkt_len,
			 const struct remappr_radio_view *view)
{
	if (s == NULL || pkt == NULL || view == NULL ||
	    (cls != REMAPPR_SESSION_INPUT && cls != REMAPPR_SESSION_CTRL)) {
		return REMAPPR_RC_EINVAL;
	}
	if (!s->established) {
		return REMAPPR_RC_ESTATE;
	}

	uint8_t tag = class_tag_len(cls);

	if ((size_t)view->mic_off + tag != pkt_len ||
	    view->payload_off != REMAPPR_RADIO_HDR_LEN) {
		return REMAPPR_RC_EINVAL;
	}

	struct remappr_session_dir_state *d = &s->dir[cls];
	uint64_t counter = d->tx_counter & RC_COUNTER_MASK;

	/* The seq byte IS the counter's low byte — stamped before AAD. */
	pkt[1] = (uint8_t)(counter & 0xFFU);

	uint8_t nonce[RC_NONCE_LEN];
	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	size_t out_len = 0;

	make_nonce(nonce, (uint8_t)s->role, counter);

	if (remappr_crypto_aead_ccm_seal(s->key[cls], tag, nonce, RC_NONCE_LEN,
					 pkt, REMAPPR_RADIO_HDR_LEN,
					 &pkt[view->payload_off],
					 view->payload_len, buf, sizeof(buf),
					 &out_len) != REMAPPR_CRYPTO_OK) {
		return REMAPPR_RC_ECRYPTO;
	}

	memcpy(&pkt[view->payload_off], buf, out_len);
	d->tx_counter++;
	return REMAPPR_RC_OK;
}

/* §17 abuse limit: MIC failures within the current window. */
static bool mic_window_trip(struct remappr_session *s, uint32_t now_ms)
{
	if (!s->mic_window_open ||
	    (uint32_t)(now_ms - s->mic_window_start_ms) >
		    REMAPPR_SESSION_MIC_WINDOW_MS) {
		s->mic_window_open = true;
		s->mic_window_start_ms = now_ms;
		s->mic_fail_count = 1U;
		return false;
	}
	if (s->mic_fail_count < UINT8_MAX) {
		s->mic_fail_count++;
	}
	return s->mic_fail_count >= REMAPPR_SESSION_MIC_FAILS;
}

/* MIC failures in a row on one class (REMAPPR_SESSION_MIC_RUN_MAX). */
static bool mic_run_trip(struct remappr_session *s,
			 enum remappr_session_class cls, uint8_t seq)
{
	if (s->mic_run[cls] != 0U && s->mic_run_seq[cls] == seq) {
		return false; /* a retransmitted copy of the frame that just failed */
	}
	s->mic_run_seq[cls] = seq;
	if (s->mic_run[cls] < UINT8_MAX) {
		s->mic_run[cls]++;
	}
	return s->mic_run[cls] >= REMAPPR_SESSION_MIC_RUN_MAX;
}

/* A frame failed its MIC: true when the link should be dropped. Both limits
 * are updated every time. */
static bool mic_fail(struct remappr_session *s, enum remappr_session_class cls,
		     uint8_t seq, uint32_t now_ms)
{
	bool window = mic_window_trip(s, now_ms);
	bool run = mic_run_trip(s, cls, seq);

	return window || run;
}

/* Try @p *candidate, then the same low byte in each of the next
 * CONFIG_REMAPPR_RADIO_SESSION_RESYNC_BLOCKS 256-blocks: a peer that sealed
 * 256+ frames we never heard (an asymmetric link: we hear nothing it sends,
 * it still hears our beacons) is ahead by whole blocks, and without this every
 * frame it sends from then on fails until the MIC-run limit drops the link.
 * Only frames already past the replay check get here, so a candidate is always
 * above rx_last. On success *candidate is the counter that opened. */
static bool open_candidates(struct remappr_session *s, enum remappr_session_class cls,
			    const uint8_t *pkt, const struct remappr_radio_view *view,
			    uint64_t *candidate, uint8_t *buf, size_t *out_len)
{
	const uint8_t tag = class_tag_len(cls);
	const size_t ct_len = (size_t)view->payload_len + tag;
	const uint8_t peer = (s->role == REMAPPR_SESSION_DEVICE)
				     ? (uint8_t)REMAPPR_SESSION_DONGLE
				     : (uint8_t)REMAPPR_SESSION_DEVICE;
	/* The first frame of a session has no block to be ahead of. */
	const uint32_t blocks = s->rx_any[cls] ? CONFIG_REMAPPR_RADIO_SESSION_RESYNC_BLOCKS : 0U;
	uint8_t nonce[RC_NONCE_LEN];

	for (uint32_t b = 0; b <= blocks; b++) {
		uint64_t c = *candidate + ((uint64_t)b << 8);

		if (c > RC_COUNTER_MASK) {
			return false; /* past the 40-bit space: a rekey is long overdue */
		}
		make_nonce(nonce, peer, c);
		if (remappr_crypto_aead_ccm_open(s->key[cls], tag, nonce, RC_NONCE_LEN, pkt,
						 REMAPPR_RADIO_HDR_LEN, &pkt[view->payload_off],
						 ct_len, buf, REMAPPR_RADIO_PKT_MAX,
						 out_len) == REMAPPR_CRYPTO_OK) {
			*candidate = c;
			return true;
		}
	}
	return false;
}

int remappr_session_open(struct remappr_session *s,
			 enum remappr_session_class cls,
			 uint8_t *pkt, size_t pkt_len,
			 const struct remappr_radio_view *view,
			 uint32_t now_ms, bool *drop_link)
{
	if (drop_link != NULL) {
		*drop_link = false;
	}
	if (s == NULL || pkt == NULL || view == NULL ||
	    (cls != REMAPPR_SESSION_INPUT && cls != REMAPPR_SESSION_CTRL)) {
		return REMAPPR_RC_EINVAL;
	}
	if (!s->established) {
		return REMAPPR_RC_ESTATE;
	}

	uint8_t tag = class_tag_len(cls);

	if ((size_t)view->mic_off + tag != pkt_len ||
	    view->payload_off != REMAPPR_RADIO_HDR_LEN) {
		return REMAPPR_RC_EINVAL;
	}

	struct remappr_session_dir_state *d = &s->dir[cls];
	uint8_t seq = pkt[1];
	uint64_t candidate;

	if (s->rx_any[cls]) {
		/* An exact re-delivery of the last frame (ESB-level
		 * retransmit) is a benign duplicate — drop WITHOUT counting
		 * it as an attack. The rare false hit (a genuine packet
		 * exactly 256 sends later, after a >2 s outage) just costs
		 * one frame; the next one resyncs. */
		if (seq == (uint8_t)(d->rx_last & 0xFFU)) {
			return REMAPPR_RC_EREPLAY;
		}
		candidate = (d->rx_last & ~0xFFULL) | seq;
		if (candidate <= d->rx_last) {
			candidate += 0x100U;
		}
	} else {
		/* First packet of the session: counters started at zero. */
		candidate = seq;
	}

	uint8_t buf[REMAPPR_RADIO_PKT_MAX];
	size_t out_len = 0;

	if (!open_candidates(s, cls, pkt, view, &candidate, buf, &out_len)) {
		bool drop = mic_fail(s, cls, seq, now_ms);

		if (drop_link != NULL) {
			*drop_link = drop;
		}
		return REMAPPR_RC_EAUTH;
	}
	if (out_len != view->payload_len) {
		return REMAPPR_RC_ECRYPTO;
	}

	memcpy(&pkt[view->payload_off], buf, out_len);
	d->rx_last = candidate;
	s->rx_any[cls] = true;
	s->mic_run[cls] = 0U;
	return REMAPPR_RC_OK;
}

bool remappr_session_needs_rekey(const struct remappr_session *s)
{
	return s->established &&
	       (s->dir[REMAPPR_SESSION_INPUT].tx_counter >=
			REMAPPR_SESSION_REKEY_AT ||
		s->dir[REMAPPR_SESSION_CTRL].tx_counter >=
			REMAPPR_SESSION_REKEY_AT);
}
