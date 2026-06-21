/*
 * Pairing (§17): the full device<->dongle handshake on native_sim — both
 * sides land on the same LTK, version negotiation, link assignment, the
 * confirm tags actually authenticate the transcript, and tampering fails.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/radio_crypto.h>

#include <string.h>

ZTEST_SUITE(radio_pairing, NULL, NULL, NULL, NULL, NULL);

static const struct remappr_pair_link test_link = {
	.pipe = 3,
	.addr_base = {0xE7, 0xE7, 0xE7, 0xE7},
	.addr_prefix = 0xC3,
};

/* Run a clean handshake; leaves both FSMs PAIRED. */
static void handshake(struct remappr_pair_dev *dev,
		      struct remappr_pair_dgl *dgl)
{
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done[REMAPPR_PAIR_DONE_LEN];

	memset(dev, 0, sizeof(*dev));
	memset(dgl, 0, sizeof(*dgl));

	zassert_equal(remappr_pair_dev_start(dev, REMAPPR_RADIO_DEV_KEYBOARD,
					     1, 1, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	zassert_equal(remappr_pair_dgl_handle_req(dgl, 1, 1, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(remappr_pair_dev_handle_rsp(dev, rsp, sizeof(rsp),
						  confirm, sizeof(confirm)),
		      REMAPPR_PAIR_CONFIRM_LEN);
	zassert_equal(remappr_pair_dgl_handle_confirm(dgl, confirm,
						      sizeof(confirm), done,
						      sizeof(done)),
		      REMAPPR_PAIR_DONE_LEN);
	zassert_equal(remappr_pair_dev_handle_done(dev, done, sizeof(done)),
		      REMAPPR_RC_OK);
}

ZTEST(radio_pairing, test_handshake_agrees_on_ltk)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;

	handshake(&dev, &dgl);

	zassert_equal(dev.state, REMAPPR_PAIR_DEV_PAIRED);
	zassert_equal(dgl.state, REMAPPR_PAIR_DGL_PAIRED);

	/* ECDH worked: both ends derived the SAME 16-byte LTK… */
	zassert_mem_equal(dev.ltk, dgl.ltk, REMAPPR_RADIO_LTK_LEN);

	/* …and it is not degenerate. */
	uint8_t zeros[REMAPPR_RADIO_LTK_LEN] = {0};

	zassert_true(memcmp(dev.ltk, zeros, sizeof(zeros)) != 0);

	/* The device learned its link assignment and the version. */
	zassert_equal(dev.version, 1);
	zassert_equal(dev.link.pipe, test_link.pipe);
	zassert_mem_equal(dev.link.addr_base, test_link.addr_base,
			  REMAPPR_PAIR_ADDR_LEN);
	zassert_equal(dev.link.addr_prefix, test_link.addr_prefix);
	zassert_equal(dgl.device_type, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Two handshakes never agree on the same key (fresh ephemerals). */
	struct remappr_pair_dev dev2;
	struct remappr_pair_dgl dgl2;

	handshake(&dev2, &dgl2);
	zassert_true(memcmp(dev.ltk, dev2.ltk, REMAPPR_RADIO_LTK_LEN) != 0);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
	remappr_pair_dev_reset(&dev2);
	remappr_pair_dgl_reset(&dgl2);
}

ZTEST(radio_pairing, test_payloads_fit_pair_report)
{
	/* Every handshake payload must fit REMAPPR_RADIO_REPORT_PAIR. */
	zassert_true(REMAPPR_PAIR_REQ_LEN <= REMAPPR_RADIO_PAIR_MAX);
	zassert_true(REMAPPR_PAIR_RSP_LEN <= REMAPPR_RADIO_PAIR_MAX);
	zassert_true(REMAPPR_PAIR_CONFIRM_LEN <= REMAPPR_RADIO_PAIR_MAX);
	zassert_true(REMAPPR_PAIR_DONE_LEN <= REMAPPR_RADIO_PAIR_MAX);
	zassert_true(REMAPPR_SESSION_REQ_LEN <= REMAPPR_RADIO_PAIR_MAX);
	zassert_true(REMAPPR_SESSION_RSP_LEN <= REMAPPR_RADIO_PAIR_MAX);
}

ZTEST(radio_pairing, test_version_negotiation)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	/* Device speaks [2,5], dongle [4,9] -> negotiated 5 (highest common). */
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE,
					     2, 5, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 4, 9, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(dgl.version, 5);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);

	/* Disjoint ranges -> EVERSION, dongle FAILED (§36: never half-pair). */
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE,
					     1, 2, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 3, 4, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_RC_EVERSION);
	zassert_equal(dgl.state, REMAPPR_PAIR_DGL_FAILED);

	/* And the device rejects an RSP claiming a version outside its
	 * range (a downgrade attempt). */
	memset(&dgl, 0, sizeof(dgl));
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 9, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	rsp[1] = 9; /* forge: outside the device's [1,2] */
	rsp[2] = 0;

	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];

	zassert_equal(remappr_pair_dev_handle_rsp(&dev, rsp, sizeof(rsp),
						  confirm, sizeof(confirm)),
		      REMAPPR_RC_EVERSION);
	zassert_equal(dev.state, REMAPPR_PAIR_DEV_FAILED);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

ZTEST(radio_pairing, test_tampered_transcript_fails_confirm)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done[REMAPPR_PAIR_DONE_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD,
					     1, 1, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);

	/* MITM flips a bit in the REQ the dongle sees: ECDH then disagrees
	 * (different transcript AND different shared secret), so the
	 * device's confirm tag must not verify. */
	uint8_t forged_req[REMAPPR_PAIR_REQ_LEN];

	memcpy(forged_req, req, sizeof(forged_req));
	forged_req[10] ^= 0x01U; /* inside pub_dev */

	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link,
						  forged_req, sizeof(forged_req),
						  rsp, sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(remappr_pair_dev_handle_rsp(&dev, rsp, sizeof(rsp),
						  confirm, sizeof(confirm)),
		      REMAPPR_PAIR_CONFIRM_LEN);
	zassert_equal(remappr_pair_dgl_handle_confirm(&dgl, confirm,
						      sizeof(confirm), done,
						      sizeof(done)),
		      REMAPPR_RC_EAUTH);
	zassert_equal(dgl.state, REMAPPR_PAIR_DGL_FAILED);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

ZTEST(radio_pairing, test_forged_done_fails)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done[REMAPPR_PAIR_DONE_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD,
					     1, 1, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(remappr_pair_dev_handle_rsp(&dev, rsp, sizeof(rsp),
						  confirm, sizeof(confirm)),
		      REMAPPR_PAIR_CONFIRM_LEN);
	zassert_equal(remappr_pair_dgl_handle_confirm(&dgl, confirm,
						      sizeof(confirm), done,
						      sizeof(done)),
		      REMAPPR_PAIR_DONE_LEN);

	done[5] ^= 0x80U;
	zassert_equal(remappr_pair_dev_handle_done(&dev, done, sizeof(done)),
		      REMAPPR_RC_EAUTH);
	zassert_equal(dev.state, REMAPPR_PAIR_DEV_FAILED);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

ZTEST(radio_pairing, test_fsm_order_and_bad_args)
{
	struct remappr_pair_dev dev;
	uint8_t buf[REMAPPR_PAIR_RSP_LEN] = {0};
	uint8_t out[REMAPPR_PAIR_CONFIRM_LEN];

	memset(&dev, 0, sizeof(dev));

	/* RSP before start -> ESTATE. */
	buf[0] = REMAPPR_PAIR_OP_RSP;
	zassert_equal(remappr_pair_dev_handle_rsp(&dev, buf, sizeof(buf), out,
						  sizeof(out)),
		      REMAPPR_RC_ESTATE);

	/* Bad device type / inverted version range / small buffer. */
	uint8_t req[REMAPPR_PAIR_REQ_LEN];

	zassert_equal(remappr_pair_dev_start(&dev, 0x77, 1, 1, req,
					     sizeof(req)),
		      REMAPPR_RC_EINVAL);
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE, 3,
					     2, req, sizeof(req)),
		      REMAPPR_RC_EINVAL);
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE, 1,
					     1, req, 10),
		      REMAPPR_RC_ENOSPC);

	/* Wrong op byte -> EBADOP, FSM unharmed. */
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE, 1,
					     1, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	buf[0] = 0x7F;
	zassert_equal(remappr_pair_dev_handle_rsp(&dev, buf, sizeof(buf), out,
						  sizeof(out)),
		      REMAPPR_RC_EBADOP);
	zassert_equal(dev.state, REMAPPR_PAIR_DEV_WAIT_RSP);

	remappr_pair_dev_reset(&dev);
	zassert_equal(dev.state, REMAPPR_PAIR_DEV_IDLE);
}

/* A lost PAIR_DONE must be recoverable: the device re-sends its CONFIRM and the
 * already-PAIRED dongle has to replay the identical DONE (idempotent close),
 * never reject it and strand the device in WAIT_DONE. */
ZTEST(radio_pairing, test_confirm_done_replay_idempotent)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done1[REMAPPR_PAIR_DONE_LEN];
	uint8_t done2[REMAPPR_PAIR_DONE_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD,
					     1, 1, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(remappr_pair_dev_handle_rsp(&dev, rsp, sizeof(rsp),
						  confirm, sizeof(confirm)),
		      REMAPPR_PAIR_CONFIRM_LEN);

	/* First CONFIRM -> DONE, dongle PAIRED. */
	zassert_equal(remappr_pair_dgl_handle_confirm(&dgl, confirm,
						      sizeof(confirm), done1,
						      sizeof(done1)),
		      REMAPPR_PAIR_DONE_LEN);
	zassert_equal(dgl.state, REMAPPR_PAIR_DGL_PAIRED);

	/* DONE lost on air -> same CONFIRM again -> identical DONE re-emitted. */
	zassert_equal(remappr_pair_dgl_handle_confirm(&dgl, confirm,
						      sizeof(confirm), done2,
						      sizeof(done2)),
		      REMAPPR_PAIR_DONE_LEN);
	zassert_equal(dgl.state, REMAPPR_PAIR_DGL_PAIRED);
	zassert_mem_equal(done1, done2, REMAPPR_PAIR_DONE_LEN);

	/* A corrupt CONFIRM after PAIRED is rejected but must NOT drop the
	 * replay state — a later good retransmit still has to be able to close. */
	uint8_t bad[REMAPPR_PAIR_CONFIRM_LEN];

	memcpy(bad, confirm, sizeof(bad));
	bad[1] ^= 0x40U;
	zassert_equal(remappr_pair_dgl_handle_confirm(&dgl, bad, sizeof(bad),
						      done2, sizeof(done2)),
		      REMAPPR_RC_EAUTH);
	zassert_equal(dgl.state, REMAPPR_PAIR_DGL_PAIRED);

	/* The device accepts the replayed DONE exactly as the original. */
	zassert_equal(remappr_pair_dev_handle_done(&dev, done1, sizeof(done1)),
		      REMAPPR_RC_OK);
	zassert_equal(dev.state, REMAPPR_PAIR_DEV_PAIRED);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}
