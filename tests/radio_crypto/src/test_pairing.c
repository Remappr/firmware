/*
 * Pairing (§17): the full device<->dongle handshake on native_sim — both
 * sides land on the same LTK, version negotiation, link assignment, the
 * confirm tags actually authenticate the transcript, and tampering fails.
 * Also covers the v2 REQ device_id tail (re-pair pipe reuse), the v3 REQ
 * node_role tail (which node is the master), and the dongle's back-compat
 * acceptance of the v2 44-byte and pre-v2 38-byte REQ.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

/* A non-zero device_id so reuse-match logic has something real to key on. */
static const uint8_t test_device_id[REMAPPR_PAIR_DEVICE_ID_LEN] = {
	0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6,
};

/* A node's election-role low byte reported in the v3 PAIR_REQ:
 * STANDALONE_MAIN (0x01) | USB_OUTPUT (0x10). Its MAIN bit tells the dongle this
 * node is the master. (Literal to keep the test free of node_election.h.) */
#define TEST_NODE_ROLE 0x11U

/* Run a clean handshake with @p device_id (NULL = none); leaves both PAIRED.
 * Always carries TEST_NODE_ROLE so the dongle side ends up holding it. */
static void handshake_id(struct remappr_pair_dev *dev,
			 struct remappr_pair_dgl *dgl,
			 const uint8_t *device_id)
{
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done[REMAPPR_PAIR_DONE_LEN];

	memset(dev, 0, sizeof(*dev));
	memset(dgl, 0, sizeof(*dgl));

	zassert_equal(remappr_pair_dev_start(dev, REMAPPR_RADIO_DEV_KEYBOARD,
					     1, 1, device_id, TEST_NODE_ROLE,
					     req, sizeof(req)),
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

static void handshake(struct remappr_pair_dev *dev, struct remappr_pair_dgl *dgl)
{
	handshake_id(dev, dgl, NULL);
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

/* A joystick pairs like a keyboard or mouse (input-layout plan §7); a device
 * type past JOYSTICK is refused on both ends. */
ZTEST(radio_pairing, test_joystick_pairs_unknown_type_refused)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done[REMAPPR_PAIR_DONE_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_JOYSTICK,
					     1, 1, test_device_id,
					     TEST_NODE_ROLE, req, sizeof(req)),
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
	zassert_equal(remappr_pair_dev_handle_done(&dev, done, sizeof(done)),
		      REMAPPR_RC_OK);
	zassert_equal(dgl.device_type, REMAPPR_RADIO_DEV_JOYSTICK);
	zassert_mem_equal(dev.ltk, dgl.ltk, REMAPPR_RADIO_LTK_LEN);

	/* The node will not ask as a type past JOYSTICK… */
	remappr_pair_dev_reset(&dev);
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_JOYSTICK + 1,
					     1, 1, NULL, 0, req, sizeof(req)),
		      REMAPPR_RC_EINVAL);

	/* …and the dongle refuses a REQ that carries one. */
	remappr_pair_dgl_reset(&dgl);
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_JOYSTICK,
					     1, 1, NULL, 0, req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	req[5] = REMAPPR_RADIO_DEV_JOYSTICK + 1;
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
						  sizeof(req), rsp,
						  sizeof(rsp)),
		      REMAPPR_RC_EINVAL);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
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
	/* The v2 REQ is the legacy REQ plus the device_id tail; the v3 REQ is the
	 * v2 REQ plus the one node_role byte. */
	zassert_equal(REMAPPR_PAIR_REQ_LEN_V2,
		      REMAPPR_PAIR_REQ_LEN_LEGACY + REMAPPR_PAIR_DEVICE_ID_LEN);
	zassert_equal(REMAPPR_PAIR_REQ_LEN, REMAPPR_PAIR_REQ_LEN_V2 + 1U);
	/* node_role is the very last REQ byte. */
	zassert_equal(REMAPPR_PAIR_NODE_ROLE_OFF, REMAPPR_PAIR_REQ_LEN - 1U);
}

/* The v2 REQ carries the node's device_id in its tail; the dongle parses and
 * stores it (so a later re-pair can match it) and a full handshake still works. */
ZTEST(radio_pairing, test_v2_req_carries_device_id)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];

	memset(&dev, 0, sizeof(dev));
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD, 1,
					     1, test_device_id, TEST_NODE_ROLE,
					     req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	/* device_id sits right after op|proto|type|pub (the legacy REQ length). */
	zassert_mem_equal(&req[REMAPPR_PAIR_REQ_LEN_LEGACY], test_device_id,
			  REMAPPR_PAIR_DEVICE_ID_LEN);
	remappr_pair_dev_reset(&dev);

	/* Full handshake; the dongle FSM ends up holding the device_id + v3 len. */
	handshake_id(&dev, &dgl, test_device_id);
	zassert_equal(dgl.req_len, REMAPPR_PAIR_REQ_LEN);
	zassert_mem_equal(dgl.device_id, test_device_id,
			  REMAPPR_PAIR_DEVICE_ID_LEN);
	zassert_mem_equal(dev.ltk, dgl.ltk, REMAPPR_RADIO_LTK_LEN);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

/* The v3 REQ appends the node's election-role low byte; the device serializes it
 * as the final REQ byte and the dongle parses it into p->node_role (so it knows
 * which node is the master). */
ZTEST(radio_pairing, test_v3_req_carries_node_role)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];

	memset(&dev, 0, sizeof(dev));
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD, 1,
					     1, test_device_id, TEST_NODE_ROLE,
					     req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	zassert_equal(req[REMAPPR_PAIR_NODE_ROLE_OFF], TEST_NODE_ROLE);
	zassert_equal(dev.node_role, TEST_NODE_ROLE);
	remappr_pair_dev_reset(&dev);

	/* A full v3 handshake leaves the dongle FSM holding the role. */
	handshake_id(&dev, &dgl, test_device_id);
	zassert_equal(dgl.req_len, REMAPPR_PAIR_REQ_LEN);
	zassert_equal(dgl.node_role, TEST_NODE_ROLE);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

/* Back-compat: the dongle accepts a v2 44-byte REQ (device_id, no node_role) and
 * leaves node_role = 0 (unknown), so a pre-v3 node still pairs and simply reports
 * no master role. The transcript is hashed at the length the node actually sent. */
ZTEST(radio_pairing, test_v2_req_has_no_role)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD, 1,
					     1, test_device_id, TEST_NODE_ROLE,
					     req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);
	/* Feed only the v2 prefix (44 B) — a pre-v3 node's frame. */
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
						  REMAPPR_PAIR_REQ_LEN_V2, rsp,
						  sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(dgl.req_len, REMAPPR_PAIR_REQ_LEN_V2);
	zassert_equal(dgl.node_role, 0);
	zassert_mem_equal(dgl.device_id, test_device_id,
			  REMAPPR_PAIR_DEVICE_ID_LEN);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

/* A NULL device_id serializes an all-zero tail = "unknown" (no reuse). */
ZTEST(radio_pairing, test_null_device_id_is_zero_tail)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t zeros[REMAPPR_PAIR_DEVICE_ID_LEN] = {0};

	handshake_id(&dev, &dgl, NULL);
	zassert_equal(dgl.req_len, REMAPPR_PAIR_REQ_LEN);
	zassert_mem_equal(dgl.device_id, zeros, REMAPPR_PAIR_DEVICE_ID_LEN);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}

/* Back-compat: the dongle accepts a pre-v2 38-byte REQ (no device_id) and
 * records req_len = 38 with an all-zero device_id, so it hashes the transcript
 * at the length the legacy device used and never falsely matches a stored bond. */
ZTEST(radio_pairing, test_legacy_req_accepted)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t zeros[REMAPPR_PAIR_DEVICE_ID_LEN] = {0};

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	/* Borrow a real REQ's first 38 bytes as a stand-in for a legacy device's
	 * frame (op|proto|type|pub — exactly the pre-v2 layout). */
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD, 1,
					     1, test_device_id, TEST_NODE_ROLE,
					     req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);

	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
						  REMAPPR_PAIR_REQ_LEN_LEGACY,
						  rsp, sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(dgl.req_len, REMAPPR_PAIR_REQ_LEN_LEGACY);
	zassert_mem_equal(dgl.device_id, zeros, REMAPPR_PAIR_DEVICE_ID_LEN);

	/* A length that is none of 45 / 44 / 38 is rejected outright. */
	memset(&dgl, 0, sizeof(dgl));
	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
						  40U, rsp, sizeof(rsp)),
		      REMAPPR_RC_EBADOP);

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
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
					     2, 5, NULL, 0, req, sizeof(req)),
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
					     1, 2, NULL, 0, req, sizeof(req)),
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
					     1, 1, NULL, 0, req, sizeof(req)),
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

/* Tampering the device_id tail also breaks the confirm tag — it is inside the
 * transcript the tags authenticate, so it cannot be silently rewritten. */
ZTEST(radio_pairing, test_tampered_device_id_fails_confirm)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];
	uint8_t confirm[REMAPPR_PAIR_CONFIRM_LEN];
	uint8_t done[REMAPPR_PAIR_DONE_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD, 1,
					     1, test_device_id, TEST_NODE_ROLE,
					     req, sizeof(req)),
		      REMAPPR_PAIR_REQ_LEN);

	uint8_t forged_req[REMAPPR_PAIR_REQ_LEN];

	memcpy(forged_req, req, sizeof(forged_req));
	forged_req[REMAPPR_PAIR_REQ_LEN_LEGACY] ^= 0x01U; /* flip a device_id bit */

	zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link,
						  forged_req, sizeof(forged_req),
						  rsp, sizeof(rsp)),
		      REMAPPR_PAIR_RSP_LEN);
	zassert_equal(remappr_pair_dev_handle_rsp(&dev, rsp, sizeof(rsp),
						  confirm, sizeof(confirm)),
		      REMAPPR_PAIR_CONFIRM_LEN);
	/* dgl hashed the forged id, dev hashed the real one -> tags disagree. */
	zassert_equal(remappr_pair_dgl_handle_confirm(&dgl, confirm,
						      sizeof(confirm), done,
						      sizeof(done)),
		      REMAPPR_RC_EAUTH);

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
					     1, 1, NULL, 0, req, sizeof(req)),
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

	zassert_equal(remappr_pair_dev_start(&dev, 0x77, 1, 1, NULL, 0, req,
					     sizeof(req)),
		      REMAPPR_RC_EINVAL);
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE, 3,
					     2, NULL, 0, req, sizeof(req)),
		      REMAPPR_RC_EINVAL);
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE, 1,
					     1, NULL, 0, req, 10),
		      REMAPPR_RC_ENOSPC);

	/* Wrong op byte -> EBADOP, FSM unharmed. */
	zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_MOUSE, 1,
					     1, NULL, 0, req, sizeof(req)),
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
					     1, 1, NULL, 0, req, sizeof(req)),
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

/* Restarting an exchange WITHOUT an explicit reset (a mid-handshake retry) must
 * destroy the previous ephemeral key instead of overwriting its handle — a
 * plain memset leaked one PSA key slot per abandoned exchange, so a few dozen
 * restarts exhausted the key store and keygen started failing. */
ZTEST(radio_pairing, test_restart_does_not_leak_ephemeral_keys)
{
	struct remappr_pair_dev dev;
	struct remappr_pair_dgl dgl;
	uint8_t req[REMAPPR_PAIR_REQ_LEN];
	uint8_t rsp[REMAPPR_PAIR_RSP_LEN];

	memset(&dev, 0, sizeof(dev));
	memset(&dgl, 0, sizeof(dgl));

	/* Well past any PSA key-slot pool (MBEDTLS_PSA_KEY_SLOT_COUNT). */
	for (int i = 0; i < 64; i++) {
		zassert_equal(remappr_pair_dev_start(&dev, REMAPPR_RADIO_DEV_KEYBOARD,
						     1, 1, NULL, 0, req, sizeof(req)),
			      REMAPPR_PAIR_REQ_LEN, "dev restart %d", i);
		zassert_equal(remappr_pair_dgl_handle_req(&dgl, 1, 1, &test_link, req,
							  sizeof(req), rsp,
							  sizeof(rsp)),
			      REMAPPR_PAIR_RSP_LEN, "dgl restart %d", i);
	}

	remappr_pair_dev_reset(&dev);
	remappr_pair_dgl_reset(&dgl);
}
