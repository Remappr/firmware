/*
 * Session layer (§17): resume handshake, seal/open round-trips over real
 * radio_proto packets, the seq/counter contract, replay + duplicate
 * handling, counter resync after loss, tamper detection, the MIC-failure
 * rate limit and the rekey threshold. native_sim, PSA via mbedTLS.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/radio_crypto.h>

#include <string.h>

ZTEST_SUITE(radio_session, NULL, NULL, NULL, NULL, NULL);

static const uint8_t test_ltk[REMAPPR_RADIO_LTK_LEN] = {
	0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
	0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F,
};

/* Establish a device<->dongle session pair from test_ltk. */
static void establish(struct remappr_session *dev, struct remappr_session *dgl)
{
	uint8_t req[REMAPPR_SESSION_REQ_LEN];
	uint8_t rsp[REMAPPR_SESSION_RSP_LEN];

	memset(dev, 0, sizeof(*dev));
	memset(dgl, 0, sizeof(*dgl));

	zassert_equal(remappr_session_dev_start(dev, req, sizeof(req)),
		      REMAPPR_SESSION_REQ_LEN);
	zassert_equal(remappr_session_dgl_handle_req(dgl, test_ltk, req,
						     sizeof(req), rsp,
						     sizeof(rsp)),
		      REMAPPR_SESSION_RSP_LEN);
	zassert_equal(remappr_session_dev_complete(dev, test_ltk, rsp,
						   sizeof(rsp)),
		      REMAPPR_RC_OK);
	zassert_true(dev->established);
	zassert_true(dgl->established);
}

/* Build + seal one keyboard frame on @p dev; returns its length. */
static int sealed_kbd(struct remappr_session *dev, uint8_t fill,
		      uint8_t *pkt, size_t cap,
		      struct remappr_radio_view *view)
{
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];

	memset(nkro, fill, sizeof(nkro));

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0,
				      nkro, sizeof(nkro), pkt, cap, view);

	zassert_true(len > 0);
	zassert_equal(remappr_session_seal(dev, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, view),
		      REMAPPR_RC_OK);
	return len;
}

ZTEST(radio_session, test_seal_open_roundtrip_input)
{
	struct remappr_session dev, dgl;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;

	establish(&dev, &dgl);

	int len = sealed_kbd(&dev, 0x5A, pkt, sizeof(pkt), &v);

	/* Sealed payload is NOT the plaintext, seq = counter 0. */
	zassert_equal(pkt[1], 0x00);
	zassert_true(pkt[v.payload_off] != 0x5A ||
		     pkt[v.payload_off + 1] != 0x5A);

	/* Receiver parses then opens — plaintext restored. */
	struct remappr_radio_view rv;
	bool drop = true;

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);
	zassert_false(drop);
	for (size_t i = 0; i < REMAPPR_RADIO_KBD_PAYLOAD; i++) {
		zassert_equal(pkt[rv.payload_off + i], 0x5A);
	}

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_ctrl_roundtrip_and_domain_separation)
{
	struct remappr_session dev, dgl;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	uint8_t payload[] = "control says hi";
	struct remappr_radio_view v;

	establish(&dev, &dgl);

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 0, payload,
				      sizeof(payload), pkt, sizeof(pkt), &v);

	zassert_true(len > 0);
	zassert_equal(remappr_session_seal(&dev, REMAPPR_SESSION_CTRL, pkt,
					   (size_t)len, &v),
		      REMAPPR_RC_OK);

	/* Opening a CTRL frame with the INPUT class must fail (distinct
	 * keys + distinct tag length = §17 domain separation)… */
	struct remappr_radio_view rv;
	bool drop;

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_EINVAL); /* tag-length mismatch caught early */

	/* …while the right class opens clean. */
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_CTRL, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);
	zassert_mem_equal(&pkt[rv.payload_off], payload, sizeof(payload));

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_counter_advances_and_resyncs_after_loss)
{
	struct remappr_session dev, dgl;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v, rv;
	bool drop;

	establish(&dev, &dgl);

	/* Send 0 delivered; sends 1..200 LOST; send 201 must still open —
	 * the receiver rebuilds the counter across the gap. */
	int len = sealed_kbd(&dev, 0x11, pkt, sizeof(pkt), &v);

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);

	for (int i = 0; i < 200; i++) {
		(void)sealed_kbd(&dev, 0x22, pkt, sizeof(pkt), &v); /* lost */
	}

	len = sealed_kbd(&dev, 0x33, pkt, sizeof(pkt), &v);
	zassert_equal(pkt[1], 201 & 0xFF);
	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);
	zassert_equal(dgl.dir[REMAPPR_SESSION_INPUT].rx_last, 201U);

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_duplicate_is_replay_not_attack)
{
	struct remappr_session dev, dgl;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	uint8_t dup[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v, rv;
	bool drop;

	establish(&dev, &dgl);

	int len = sealed_kbd(&dev, 0x44, pkt, sizeof(pkt), &v);

	memcpy(dup, pkt, (size_t)len); /* ESB-level retransmit */

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);

	/* The exact same bytes again: benign duplicate — EREPLAY, no MIC
	 * failure recorded, link not dropped. */
	zassert_equal(remappr_radio_parse(dup, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, dup,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_EREPLAY);
	zassert_false(drop);
	zassert_equal(dgl.mic_fail_count, 0U);

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_tamper_fails_and_rate_limit_drops_link)
{
	struct remappr_session dev, dgl;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v, rv;
	bool drop;

	establish(&dev, &dgl);

	/* 9 garbage frames inside 10 s: EAUTH each time, link stays. */
	for (uint32_t i = 0; i < REMAPPR_SESSION_MIC_FAILS - 1U; i++) {
		int len = sealed_kbd(&dev, 0x55, pkt, sizeof(pkt), &v);

		pkt[v.payload_off] ^= 0xFFU; /* corrupt ciphertext */
		zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv),
			      REMAPPR_RP_OK);
		zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT,
						   pkt, (size_t)len, &rv,
						   100U * i, &drop),
			      REMAPPR_RC_EAUTH);
		zassert_false(drop);
	}

	/* The 10th within the window trips the §17 abuse limit. */
	int len = sealed_kbd(&dev, 0x55, pkt, sizeof(pkt), &v);

	pkt[v.payload_off] ^= 0xFFU;
	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 900U, &drop),
		      REMAPPR_RC_EAUTH);
	zassert_true(drop);

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);

	/* Spread over >10 s the window resets and the link survives. */
	establish(&dev, &dgl);
	for (uint32_t i = 0; i < 30U; i++) {
		len = sealed_kbd(&dev, 0x66, pkt, sizeof(pkt), &v);
		pkt[v.payload_off] ^= 0xFFU;
		zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv),
			      REMAPPR_RP_OK);
		zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT,
						   pkt, (size_t)len, &rv,
						   i * 11000U, &drop),
			      REMAPPR_RC_EAUTH);
		zassert_false(drop);
	}

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_two_sessions_have_distinct_keys)
{
	struct remappr_session dev1, dgl1, dev2, dgl2;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v, rv;
	bool drop;

	/* Same LTK, two establishments (a reboot): fresh salts mean the new
	 * session cannot open the old session's traffic — nonce reuse is
	 * structurally impossible (§17). */
	establish(&dev1, &dgl1);
	establish(&dev2, &dgl2);

	int len = sealed_kbd(&dev1, 0x77, pkt, sizeof(pkt), &v);

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl2, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_EAUTH);

	remappr_session_reset(&dev1);
	remappr_session_reset(&dgl1);
	remappr_session_reset(&dev2);
	remappr_session_reset(&dgl2);
}

ZTEST(radio_session, test_rekey_threshold)
{
	struct remappr_session dev, dgl;

	establish(&dev, &dgl);
	zassert_false(remappr_session_needs_rekey(&dev));

	/* Force the counter to the threshold (sending 2^24 frames in a unit
	 * test is not happening). */
	dev.dir[REMAPPR_SESSION_INPUT].tx_counter = REMAPPR_SESSION_REKEY_AT;
	zassert_true(remappr_session_needs_rekey(&dev));

	remappr_session_reset(&dev);
	zassert_false(remappr_session_needs_rekey(&dev));
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_unestablished_and_bad_args)
{
	struct remappr_session s;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct remappr_radio_view v;
	bool drop;

	memset(&s, 0, sizeof(s));

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0, nkro,
				      sizeof(nkro), pkt, sizeof(pkt), &v);

	zassert_true(len > 0);
	zassert_equal(remappr_session_seal(&s, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &v),
		      REMAPPR_RC_ESTATE);
	zassert_equal(remappr_session_open(&s, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &v, 0U, &drop),
		      REMAPPR_RC_ESTATE);

	/* Wrong-length packet vs class tag. */
	struct remappr_session dev, dgl;

	establish(&dev, &dgl);
	zassert_equal(remappr_session_seal(&dev, REMAPPR_SESSION_CTRL, pkt,
					   (size_t)len, &v),
		      REMAPPR_RC_EINVAL);

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

/* Footprint guard: the session is replicated per bonded dongle pipe, so its
 * field order is packed (u64 counters first, byte flags last) — 64 B on ARM
 * EABI and on native_sim alike. A reorder that reintroduces padding fails here. */
/* The device re-sends its REQ when the RSP is late or lost. A retransmit of
 * the REQ that made the live session gets the same RSP and keeps the keys, so a
 * device already on the first RSP still talks to us; a new REQ re-keys. */
ZTEST(radio_session, test_retransmitted_req_keeps_keys)
{
	struct remappr_session dev, dgl;
	uint8_t req[REMAPPR_SESSION_REQ_LEN];
	uint8_t rsp1[REMAPPR_SESSION_RSP_LEN];
	uint8_t rsp2[REMAPPR_SESSION_RSP_LEN];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v, rv;
	bool drop;

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));
	zassert_equal(remappr_session_dev_start(&dev, req, sizeof(req)),
		      REMAPPR_SESSION_REQ_LEN);
	zassert_equal(remappr_session_dgl_handle_req(&dgl, test_ltk, req,
						     sizeof(req), rsp1,
						     sizeof(rsp1)),
		      REMAPPR_SESSION_RSP_LEN);
	zassert_equal(remappr_session_dev_complete(&dev, test_ltk, rsp1,
						   sizeof(rsp1)),
		      REMAPPR_RC_OK);

	/* A frame already went through, then the retransmitted REQ lands. */
	int len = sealed_kbd(&dev, 0x11, pkt, sizeof(pkt), &v);

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);
	zassert_equal(remappr_session_dgl_handle_req(&dgl, test_ltk, req,
						     sizeof(req), rsp2,
						     sizeof(rsp2)),
		      REMAPPR_SESSION_RSP_LEN);
	zassert_mem_equal(rsp2, rsp1, sizeof(rsp1), "same RSP for the same REQ");

	/* Same keys and counters: the device's next frame still opens. */
	len = sealed_kbd(&dev, 0x22, pkt, sizeof(pkt), &v);
	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &rv), REMAPPR_RP_OK);
	zassert_equal(remappr_session_open(&dgl, REMAPPR_SESSION_INPUT, pkt,
					   (size_t)len, &rv, 0U, &drop),
		      REMAPPR_RC_OK);

	/* A new resume (fresh device salt) still replaces the session. */
	zassert_equal(remappr_session_dev_start(&dev, req, sizeof(req)),
		      REMAPPR_SESSION_REQ_LEN);
	zassert_equal(remappr_session_dgl_handle_req(&dgl, test_ltk, req,
						     sizeof(req), rsp2,
						     sizeof(rsp2)),
		      REMAPPR_SESSION_RSP_LEN);
	zassert_true(memcmp(rsp2, rsp1, sizeof(rsp1)) != 0, "new REQ re-keys");

	remappr_session_reset(&dev);
	remappr_session_reset(&dgl);
}

ZTEST(radio_session, test_session_struct_is_packed)
{
	/* 72: + the dongle's salt_dgl, kept to answer a retransmitted REQ. */
	zassert_true(sizeof(struct remappr_session) <= 72U,
		     "struct remappr_session grew to %u B",
		     (unsigned int)sizeof(struct remappr_session));
}
