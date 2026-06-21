/*
 * Dongle hub (§15/§16/§17): end-to-end against the REAL device-side
 * libraries — pairing through the hub, session resume, sealed keyboard/
 * mouse/consumer/system/control traffic, the keyboard OR-merge, failsafe
 * releases, the beacon's ACK bitmap and pairing flag, abuse-driven link
 * drop, and unbond. native_sim, PSA via mbedTLS.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <remappr/dongle_hub.h>

#include <string.h>

ZTEST_SUITE(dongle_hub, NULL, NULL, NULL, NULL, NULL);

static const uint8_t allowed_channels[] = {2, 8, 14, 20, 26, 32, 38, 44,
					   50, 56, 62, 68};

static const struct remappr_hub_config hub_cfg = {
	.proto_min = 1,
	.proto_max = 1,
	.addr_base = {0xE7, 0xE7, 0xE7, 0xE7},
	.addr_prefix = {0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
};

/* One simulated wireless device: its pairing FSM + session. */
struct sim_dev {
	struct remappr_pair_dev pair;
	struct remappr_session session;
};

static void hub_init(struct remappr_hub *hub)
{
	memset(hub, 0, sizeof(*hub));
	zassert_equal(remappr_hub_init(hub, &hub_cfg, allowed_channels,
				       ARRAY_SIZE(allowed_channels), 8U, NULL,
				       0),
		      REMAPPR_RP_OK);
}

/* Drive a full pairing through the hub's pipe 0. Returns the bonded pipe. */
static uint8_t pair_device(struct remappr_hub *hub, struct sim_dev *dev,
			   uint8_t device_type)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_hub_out out;
	struct remappr_radio_view v;

	memset(dev, 0, sizeof(*dev));

	int pipe = remappr_hub_pair_window(hub, true);

	zassert_true(pipe >= REMAPPR_RADIO_PIPE_FIRST &&
		     pipe <= REMAPPR_RADIO_PIPE_LAST);

	/* REQ -> hub answers RSP on pipe 0. */
	int n = remappr_pair_dev_start(&dev->pair, device_type, 1, 1, payload,
				       sizeof(payload));
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				      (size_t)n, pkt, sizeof(pkt), NULL);
	int act = remappr_hub_rx(hub, REMAPPR_RADIO_PIPE_PAIRING, pkt,
				 (size_t)len, 0U, 0U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_TX);
	zassert_equal(out.tx_pipe, REMAPPR_RADIO_PIPE_PAIRING);

	/* RSP -> device answers CONFIRM -> hub answers DONE + BOND_STORE. */
	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	n = remappr_pair_dev_handle_rsp(&dev->pair, &out.tx[v.payload_off],
					v.payload_len, payload,
					sizeof(payload));
	zassert_true(n > 0);
	len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				  (size_t)n, pkt, sizeof(pkt), NULL);
	act = remappr_hub_rx(hub, REMAPPR_RADIO_PIPE_PAIRING, pkt, (size_t)len,
			     0U, 0U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_TX | REMAPPR_HUB_ACT_BOND_STORE);
	zassert_equal(out.bond->pipe, (uint8_t)pipe);
	zassert_equal(out.bond->device_type, device_type);

	/* DONE -> device PAIRED with the same LTK the hub stored. */
	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_pair_dev_handle_done(&dev->pair,
						   &out.tx[v.payload_off],
						   v.payload_len),
		      REMAPPR_RC_OK);
	zassert_mem_equal(dev->pair.ltk, out.bond->ltk, REMAPPR_RADIO_LTK_LEN);
	zassert_equal(dev->pair.link.pipe, (uint8_t)pipe);

	/* One device per window (§17): it shut itself. */
	zassert_false(hub->pair_window);
	return (uint8_t)pipe;
}

/* Run the 2-packet session resume through the hub. */
static void resume_session(struct remappr_hub *hub, struct sim_dev *dev,
			   uint8_t pipe)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_hub_out out;
	struct remappr_radio_view v;

	int n = remappr_session_dev_start(&dev->session, payload,
					  sizeof(payload));

	zassert_true(n > 0);

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				      (size_t)n, pkt, sizeof(pkt), NULL);
	int act = remappr_hub_rx(hub, pipe, pkt, (size_t)len, 0U, 0U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_TX);
	zassert_equal(out.tx_pipe, pipe);

	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_session_dev_complete(&dev->session,
						   dev->pair.ltk,
						   &out.tx[v.payload_off],
						   v.payload_len),
		      REMAPPR_RC_OK);
}

/* Seal one input-class frame on the device and feed it to the hub. */
static int send_input(struct remappr_hub *hub, struct sim_dev *dev,
		      uint8_t pipe, uint8_t report, const uint8_t *payload,
		      size_t plen, uint32_t now_ms, uint32_t now_us,
		      struct remappr_hub_out *out)
{
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;
	int len = remappr_radio_build(report, 0, payload, plen, pkt,
				      sizeof(pkt), &v);

	zassert_true(len > 0);

	int rc = remappr_session_seal(&dev->session, REMAPPR_SESSION_INPUT,
				      pkt, (size_t)len, &v);

	zassert_equal(rc, REMAPPR_RC_OK, "seal rc=%d", rc);
	return remappr_hub_rx(hub, pipe, pkt, (size_t)len, now_ms, now_us, out);
}

static void nkro_with(uint8_t out[REMAPPR_RADIO_KBD_PAYLOAD], uint8_t byte_idx,
		      uint8_t bits)
{
	memset(out, 0, REMAPPR_RADIO_KBD_PAYLOAD);
	out[byte_idx] = bits;
}

ZTEST(dongle_hub, test_pair_resume_and_keyboard_flow)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &dev, pipe);

	/* A key press reaches the keyboard interface. */
	nkro_with(nkro, 3, 0x10);
	int act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
			     nkro, sizeof(nkro), 0U, 1000U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_KBD_REPORT);
	zassert_mem_equal(out.kbd, nkro, sizeof(nkro));

	/* A keepalive (same state, fresh seal) is NOT a duplicate report. */
	act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
			 nkro, sizeof(nkro), 1U, 9000U, &out);
	zassert_equal(act, 0);

	/* Release -> empty report. */
	memset(nkro, 0, sizeof(nkro));
	act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
			 nkro, sizeof(nkro), 2U, 12000U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_KBD_REPORT);

	uint8_t zeros[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	zassert_mem_equal(out.kbd, zeros, sizeof(zeros));

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_two_keyboards_merge_and_failsafe)
{
	static struct remappr_hub hub;
	static struct sim_dev kb1, kb2;
	struct remappr_hub_out out;
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];

	hub_init(&hub);

	uint8_t p1 = pair_device(&hub, &kb1, REMAPPR_RADIO_DEV_KEYBOARD);
	uint8_t p2 = pair_device(&hub, &kb2, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_true(p1 != p2);
	resume_session(&hub, &kb1, p1);
	resume_session(&hub, &kb2, p2);

	/* kb1 holds byte0:0x01, kb2 holds byte0:0x02 -> merge 0x03. */
	nkro_with(nkro, 0, 0x01);
	(void)send_input(&hub, &kb1, p1, REMAPPR_RADIO_REPORT_KBD_STATE, nkro,
			 sizeof(nkro), 0U, 1000U, &out);
	nkro_with(nkro, 0, 0x02);
	int act = send_input(&hub, &kb2, p2, REMAPPR_RADIO_REPORT_KBD_STATE,
			     nkro, sizeof(nkro), 0U, 2000U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_KBD_REPORT);
	zassert_equal(out.kbd[0], 0x03);

	/* kb2 goes silent past the failsafe: its contribution drops, kb1's
	 * key survives (§15 — no stuck keys, no collateral). */
	(void)send_input(&hub, &kb1, p1, REMAPPR_RADIO_REPORT_KBD_STATE,
			 (uint8_t[REMAPPR_RADIO_KBD_PAYLOAD]){0x01}, /* keepalive */
			 REMAPPR_RADIO_KBD_PAYLOAD, 50U, 90000U, &out);
	act = remappr_hub_tick(&hub, 2000U + 100000U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_KBD_REPORT);
	zassert_equal(out.kbd[0], 0x01);

	remappr_session_reset(&kb1.session);
	remappr_session_reset(&kb2.session);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_mouse_consumer_system_ctrl_routing)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_MOUSE);

	resume_session(&hub, &dev, pipe);

	/* Mouse deltas. */
	struct remappr_radio_mouse m = {.buttons = 1, .dx = -5, .dy = 9};
	uint8_t mp[REMAPPR_RADIO_MOUSE_PAYLOAD];

	zassert_equal(remappr_radio_mouse_encode(&m, mp), REMAPPR_RP_OK);

	int act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_MOUSE, mp,
			     sizeof(mp), 0U, 1000U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_MOUSE_REPORT);
	zassert_equal(out.mouse.dx, -5);
	zassert_equal(out.mouse.dy, 9);

	/* Consumer press + release. */
	uint8_t cp[REMAPPR_RADIO_CONSUMER_PAYLOAD] = {0xE9, 0x00}; /* vol up */

	act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_CONSUMER, cp,
			 sizeof(cp), 1U, 2000U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_CONSUMER);
	zassert_equal(out.consumer, 0x00E9);

	/* System usage. */
	uint8_t sp[REMAPPR_RADIO_SYSTEM_PAYLOAD] = {0x82}; /* sleep */

	act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_SYSTEM, sp,
			 sizeof(sp), 2U, 3000U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_SYSTEM);
	zassert_equal(out.system, 0x82);

	/* Control fragment (CTRL class, 16-byte MIC). */
	uint8_t ctrl_payload[] = "GET_PROFILE";
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 0,
				      ctrl_payload, sizeof(ctrl_payload), pkt,
				      sizeof(pkt), &v);

	zassert_equal(remappr_session_seal(&dev.session, REMAPPR_SESSION_CTRL,
					   pkt, (size_t)len, &v),
		      REMAPPR_RC_OK);
	act = remappr_hub_rx(&hub, pipe, pkt, (size_t)len, 3U, 4000U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_CTRL_RX);
	zassert_equal(out.ctrl_pipe, pipe);
	zassert_equal(out.ctrl_len, sizeof(ctrl_payload));
	zassert_mem_equal(out.ctrl, ctrl_payload, sizeof(ctrl_payload));

	/* Failsafe releases a held consumer usage too. */
	cp[0] = 0xE9;
	(void)send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_CONSUMER, cp,
			 sizeof(cp), 4U, 5000U, &out);
	act = remappr_hub_tick(&hub, 5000U + 100000U, &out);
	zassert_true((act & REMAPPR_HUB_ACT_CONSUMER) != 0);
	zassert_equal(out.consumer, 0U);

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_beacon_acks_and_pair_flag)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_radio_beacon b;
	uint8_t buf[REMAPPR_RADIO_BEACON_WIRE_MAX];

	hub_init(&hub);

	/* Quiet hub: empty ACK bitmap, no pair flag, the seeded map. */
	int len = remappr_hub_beacon(&hub, 4000U, buf, sizeof(buf));

	zassert_true(len > 0);
	zassert_equal(remappr_radio_beacon_decode(buf, (size_t)len, &b),
		      REMAPPR_RP_OK);
	zassert_equal(b.ack_bitmap, 0U);
	zassert_equal(b.flags, 0U);
	zassert_equal(b.ch_count, 8U);
	zassert_equal(b.epoch_us, 4000U);

	/* Pair window open -> flag set. */
	(void)remappr_hub_pair_window(&hub, true);
	len = remappr_hub_beacon(&hub, 8000U, buf, sizeof(buf));
	zassert_true(len > 0);
	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.flags, REMAPPR_RADIO_BEACON_PAIR_OPEN);
	(void)remappr_hub_pair_window(&hub, false);

	/* Traffic from a bonded device sets its ACK bit exactly once. */
	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &dev, pipe);
	len = remappr_hub_beacon(&hub, 12000U, buf, sizeof(buf));
	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.ack_bitmap, (uint8_t)(1U << pipe),
		      "resume traffic acks the pipe");

	len = remappr_hub_beacon(&hub, 16000U, buf, sizeof(buf));
	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.ack_bitmap, 0U, "ACK bits clear after each beacon");

	/* Hop-on-failure bumps map_gen in the next beacon. */
	uint8_t ch = remappr_hub_channel(&hub, 0U);
	bool changed = false;

	for (int i = 0; i < 64; i++) {
		changed = remappr_hub_channel_result(&hub, ch, false);
	}
	zassert_true(changed);
	len = remappr_hub_beacon(&hub, 20000U, buf, sizeof(buf));
	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.map_gen, 1U);

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_abuse_drops_link_until_resume)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &dev, pipe);
	nkro_with(nkro, 0, 0x01);

	/* 10 corrupted frames inside 10 s -> ACT_LINK_DROP on the last. */
	int act = 0;

	for (uint32_t i = 0; i < REMAPPR_SESSION_MIC_FAILS; i++) {
		int len = remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE,
					      0, nkro, sizeof(nkro), pkt,
					      sizeof(pkt), &v);

		zassert_equal(remappr_session_seal(&dev.session,
						   REMAPPR_SESSION_INPUT, pkt,
						   (size_t)len, &v),
			      REMAPPR_RC_OK);
		pkt[v.payload_off] ^= 0xFFU;
		act = remappr_hub_rx(&hub, pipe, pkt, (size_t)len, 100U * i,
				     1000U * i, &out);
	}
	zassert_equal(act, REMAPPR_HUB_ACT_LINK_DROP);
	zassert_equal(out.drop_pipe, pipe);

	/* Input is refused until a new resume re-establishes the session. */
	act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
			 nkro, sizeof(nkro), 2000U, 200000U, &out);
	zassert_equal(act, REMAPPR_RP_EINVAL);

	resume_session(&hub, &dev, pipe);
	act = send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
			 nkro, sizeof(nkro), 3000U, 300000U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_KBD_REPORT);

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_window_policy_and_unbond)
{
	static struct remappr_hub hub;
	struct remappr_hub_out out;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];

	hub_init(&hub);

	/* Closed window: pairing traffic is ignored (no response). */
	static struct sim_dev dev;
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];

	memset(&dev, 0, sizeof(dev));

	int n = remappr_pair_dev_start(&dev.pair, REMAPPR_RADIO_DEV_KEYBOARD,
				       1, 1, payload, sizeof(payload));
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				      (size_t)n, pkt, sizeof(pkt), NULL);

	int rc = remappr_hub_rx(&hub, REMAPPR_RADIO_PIPE_PAIRING, pkt,
				(size_t)len, 0U, 0U, &out);

	zassert_equal(rc, 0, "closed-window rx rc=%d", rc);

	/* Traffic on an unbonded data pipe is rejected. */
	zassert_equal(remappr_hub_rx(&hub, 5, pkt, (size_t)len, 0U, 0U, &out),
		      REMAPPR_RP_EINVAL);

	/* Bond all 7 pipes -> the 8th window open fails (§15 limit). */
	static struct sim_dev devs[7];

	for (int i = 0; i < 7; i++) {
		(void)pair_device(&hub, &devs[i], REMAPPR_RADIO_DEV_KEYBOARD);
	}
	zassert_equal(remappr_hub_pair_window(&hub, true), REMAPPR_RP_EINVAL);

	/* Unbond frees the pipe for a new pairing. */
	zassert_equal(remappr_hub_unbond(&hub, 4), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_pair_window(&hub, true), 4);
	zassert_equal(remappr_hub_unbond(&hub, 4), REMAPPR_RP_EINVAL);

	remappr_hub_reset(&hub);
}

/* A dropped first PAIR_DONE must not strand the device: when it re-sends the
 * same CONFIRM after the window has shut, the hub replays the identical DONE
 * and does NOT store the bond a second time, while still refusing new REQs. */
ZTEST(dongle_hub, test_pair_done_replay_recovers_lost_done)
{
	struct remappr_hub hub;
	struct sim_dev dev;
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	uint8_t confirm_pkt[REMAPPR_RADIO_PKT_MAX];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_hub_out out;
	struct remappr_radio_view v;

	hub_init(&hub);
	memset(&dev, 0, sizeof(dev));

	int pipe = remappr_hub_pair_window(&hub, true);

	zassert_true(pipe >= REMAPPR_RADIO_PIPE_FIRST);

	/* REQ -> RSP. */
	int n = remappr_pair_dev_start(&dev.pair, REMAPPR_RADIO_DEV_KEYBOARD, 1,
				       1, payload, sizeof(payload));
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				      (size_t)n, pkt, sizeof(pkt), NULL);

	zassert_equal(remappr_hub_rx(&hub, REMAPPR_RADIO_PIPE_PAIRING, pkt,
				     (size_t)len, 0U, 0U, &out),
		      REMAPPR_HUB_ACT_TX);

	/* RSP -> CONFIRM. Keep the CONFIRM packet so we can replay it. */
	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	n = remappr_pair_dev_handle_rsp(&dev.pair, &out.tx[v.payload_off],
					v.payload_len, payload,
					sizeof(payload));
	zassert_true(n > 0);

	int clen = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload,
				       (size_t)n, confirm_pkt,
				       sizeof(confirm_pkt), NULL);

	/* First CONFIRM -> DONE + BOND_STORE, window shuts. Capture DONE #1. */
	int act = remappr_hub_rx(&hub, REMAPPR_RADIO_PIPE_PAIRING, confirm_pkt,
				 (size_t)clen, 0U, 0U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_TX | REMAPPR_HUB_ACT_BOND_STORE);
	zassert_false(hub.pair_window);

	uint8_t done1[REMAPPR_PAIR_DONE_LEN];

	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	zassert_equal((int)v.payload_len, REMAPPR_PAIR_DONE_LEN);
	memcpy(done1, &out.tx[v.payload_off], REMAPPR_PAIR_DONE_LEN);

	/* DONE #1 is "lost": the device re-sends the SAME CONFIRM with the
	 * window already shut. The hub replays the identical DONE and must NOT
	 * store the bond again. */
	memset(&out, 0, sizeof(out));
	act = remappr_hub_rx(&hub, REMAPPR_RADIO_PIPE_PAIRING, confirm_pkt,
			     (size_t)clen, 0U, 0U, &out);
	zassert_equal(act, REMAPPR_HUB_ACT_TX);
	zassert_is_null(out.bond);
	zassert_false(hub.pair_window);

	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	zassert_equal((int)v.payload_len, REMAPPR_PAIR_DONE_LEN);
	zassert_mem_equal(&out.tx[v.payload_off], done1, REMAPPR_PAIR_DONE_LEN);

	/* The replayed DONE closes the device side. */
	zassert_equal(remappr_pair_dev_handle_done(&dev.pair, done1,
						   REMAPPR_PAIR_DONE_LEN),
		      REMAPPR_RC_OK);
	zassert_equal(dev.pair.state, REMAPPR_PAIR_DEV_PAIRED);

	/* A new device's REQ after the window shut is still ignored (§17). */
	memset(&out, 0, sizeof(out));
	zassert_equal(remappr_hub_rx(&hub, REMAPPR_RADIO_PIPE_PAIRING, pkt,
				     (size_t)len, 0U, 0U, &out),
		      0);

	remappr_hub_reset(&hub);
}
