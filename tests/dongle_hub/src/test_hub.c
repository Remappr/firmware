/*
 * Dongle hub (§15/§16/§17): end-to-end against the REAL device-side
 * libraries — pairing through the hub, session resume, sealed keyboard/
 * mouse/consumer/system/control traffic, the keyboard OR-merge, failsafe
 * releases, the beacon's ACK bitmap and pairing flag, abuse-driven link
 * drop, and unbond. native_sim, PSA via mbedTLS.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/battery.h>
#include <remappr/dongle_hub.h>
#include <remappr/role.h>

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

/* §5 election-role low bytes carried in the v3 PAIR_REQ (literals, mirror of
 * enum remappr_node_role — the test avoids pulling node_election.h). */
#define ROLE_STANDALONE_MAIN 0x01U
#define ROLE_CLUSTER_MAIN    0x02U
#define ROLE_FOLLOWER       0x04U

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

/* Drive a full pairing through the hub's pipe 0, sending @p device_id and
 * @p node_role in the v3 PAIR_REQ (device_id NULL = none; node_role 0 = unknown).
 * Returns the pipe the bond actually landed on — for a fresh device that is the
 * reserved free pipe; for a re-pairing device whose device_id already has a bond
 * it is the REUSED pipe (so this helper does not assume bonded == reserved). The
 * out-bond is captured into @p bond_out when non-NULL (lets a caller inspect the
 * stored device_id / node_role). */
static uint8_t pair_device_full(struct remappr_hub *hub, struct sim_dev *dev,
				uint8_t device_type, const uint8_t *device_id,
				uint8_t node_role,
				struct remappr_hub_bond *bond_out)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_hub_out out;
	struct remappr_radio_view v;

	memset(dev, 0, sizeof(*dev));

	int reserved = remappr_hub_pair_window(hub, true);

	zassert_true(reserved >= REMAPPR_RADIO_PIPE_FIRST &&
		     reserved <= REMAPPR_RADIO_PIPE_LAST);

	/* REQ -> hub answers RSP on pipe 0. */
	int n = remappr_pair_dev_start(&dev->pair, device_type, 1, 1, device_id,
				       node_role, payload, sizeof(payload));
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

	uint8_t bonded = out.bond->pipe;

	zassert_true(bonded >= REMAPPR_RADIO_PIPE_FIRST &&
		     bonded <= REMAPPR_RADIO_PIPE_LAST);
	zassert_equal(out.bond->device_type, device_type);
	/* RUCP §6: the bond carries the relay short-id (pipe for direct bonds), so
	 * the glue persists it and the host can address this node by short-id. */
	zassert_equal(out.bond->short_id, (uint16_t)bonded, "short_id = pipe at bond");
	zassert_equal(remappr_hub_short_id_to_pipe(hub, (uint16_t)bonded), bonded,
		      "short_id routes to its pipe right after pairing");
	if (bond_out != NULL) {
		*bond_out = *out.bond;
	}

	/* DONE -> device PAIRED with the same LTK the hub stored. */
	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_pair_dev_handle_done(&dev->pair,
						   &out.tx[v.payload_off],
						   v.payload_len),
		      REMAPPR_RC_OK);
	zassert_mem_equal(dev->pair.ltk, out.bond->ltk, REMAPPR_RADIO_LTK_LEN);
	zassert_equal(dev->pair.link.pipe, bonded);

	/* One device per window (§17): it shut itself. */
	zassert_false(hub->pair_window);
	return bonded;
}

/* Fresh device, no identity (NULL device_id): the common case used by most
 * tests — always lands on the reserved free pipe. */
static uint8_t pair_device(struct remappr_hub *hub, struct sim_dev *dev,
			   uint8_t device_type)
{
	return pair_device_full(hub, dev, device_type, NULL, 0U, NULL);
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
	/* ... and the button the first mouse report still holds. */
	zassert_true((act & REMAPPR_HUB_ACT_MOUSE_REPORT) != 0);
	zassert_equal(out.mouse.buttons, 0U);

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

	/* The bit is held REMAPPR_RADIO_ACK_HOLD_PERIODS beacons, then clears. */
	uint32_t epoch = 12000U;

	for (uint32_t i = 1U; i < REMAPPR_RADIO_ACK_HOLD_PERIODS; i++) {
		epoch += 4000U;
		len = remappr_hub_beacon(&hub, epoch, buf, sizeof(buf));
		(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
		zassert_equal(b.ack_bitmap, (uint8_t)(1U << pipe), "held (%u)", i);
	}
	len = remappr_hub_beacon(&hub, 16000U, buf, sizeof(buf));
	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.ack_bitmap, 0U, "ACK bit clears after the hold");

	/* A failing window marks the channel bad but changes nothing; a planned
	 * change step bumps map_gen in the next beacon. */
	uint8_t ch = remappr_hub_channel(&hub, 0U);
	bool bad = false;

	for (int i = 0; i < 64; i++) {
		bad = remappr_hub_channel_result(&hub, ch, false);
	}
	zassert_true(bad);
	zassert_equal(hub.chanmap.map_gen, 0U, "no change on its own");
	zassert_equal(remappr_chanmap_plan_bad(&hub.chanmap), 1);
	zassert_true(remappr_chanmap_plan_step(&hub.chanmap));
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

	/* Corrupted frames in a row -> ACT_LINK_DROP on the
	 * REMAPPR_SESSION_MIC_RUN_MAX-th. */
	int act = 0;

	for (uint32_t i = 0; i < REMAPPR_SESSION_MIC_RUN_MAX; i++) {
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
				       1, 1, NULL, 0U, payload, sizeof(payload));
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

/* Durable re-pair: a node that re-pairs (same device_id) lands back on its
 * EXISTING pipe instead of leaking a fresh one — the dongle recognises the id
 * and reuses the bond. This is the fix for the pipe exhaustion seen on the bench
 * (every unpair -> re-pair otherwise consumed a new pipe until the table filled). */
ZTEST(dongle_hub, test_repair_reuses_pipe_by_device_id)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	const uint8_t id_a[REMAPPR_PAIR_DEVICE_ID_LEN] = {
		0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
	};
	struct remappr_hub_bond bond;

	hub_init(&hub);

	/* First pair: first free pipe; the bond records the node device_id. */
	uint8_t first = pair_device_full(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD,
					 id_a, 0U, &bond);

	zassert_mem_equal(bond.device_id, id_a, REMAPPR_PAIR_DEVICE_ID_LEN,
			  "bond carries the node device_id");

	/* The roster surfaces the same id in device_id_tail (§5.9, bytes 7..12). */
	uint8_t rec[REMAPPR_DONGLE_NS_NODE_REC];

	zassert_equal(remappr_dongle_ns_get_node_info(&hub, first, rec,
						      sizeof(rec)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_mem_equal(&rec[7], id_a, REMAPPR_PAIR_DEVICE_ID_LEN,
			  "device_id_tail populated from the stored bond");

	/* Re-pair the SAME node (same id, fresh ephemeral keys — as after a reboot
	 * or unpair). It must reuse the SAME pipe, not consume another. */
	uint8_t again = pair_device_full(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD,
					 id_a, 0U, NULL);

	zassert_equal(again, first, "re-pair reuses the node's existing pipe");

	/* Exactly one bond -> no pipe leak across the re-pair. */
	uint8_t resp[8 * REMAPPR_DONGLE_NS_NODE_REC];

	zassert_equal(remappr_dongle_ns_list_nodes(&hub, resp, sizeof(resp)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC,
		      "single bond survives the re-pair");

	remappr_pair_dev_reset(&dev.pair);
	remappr_hub_reset(&hub);
}

/* GET_LINK_STATS (§5.9 verb 0x08): the encoder mirrors the live §16 chanmap —
 * header (version/map/gen/pool/window/threshold) + one per-channel PER record,
 * and tracks a windowed adaptive swap (map change + gen bump). */
ZTEST(dongle_hub, test_link_stats_encoding_tracks_chanmap)
{
	static struct remappr_hub hub;
	uint8_t resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR +
		     REMAPPR_RADIO_HOP_MAX * REMAPPR_DONGLE_NS_CHAN_REC];

	hub_init(&hub);

	int n = remappr_dongle_ns_link_stats(&hub, resp, sizeof(resp));

	zassert_equal(n, (int)(REMAPPR_DONGLE_NS_LINK_STATS_HDR +
			       8U * REMAPPR_DONGLE_NS_CHAN_REC));
	zassert_equal(resp[0], 1, "reply format version");
	zassert_equal(resp[1], 8, "map_count");
	zassert_equal(resp[2], 0, "map_gen starts at 0");
	zassert_equal(resp[3], ARRAY_SIZE(allowed_channels) - 8U, "pool_count");
	zassert_equal((uint16_t)(resp[4] | (resp[5] << 8)),
		      REMAPPR_CHANMAP_WINDOW_DEFAULT, "window");
	zassert_equal(resp[6], REMAPPR_CHANMAP_FAIL_PCT_DEFAULT, "fail_pct");
	for (uint8_t i = 0; i < 8U; i++) {
		const uint8_t *rec =
			&resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR +
			      i * REMAPPR_DONGLE_NS_CHAN_REC];

		zassert_equal(rec[0], allowed_channels[i], "map channel");
		zassert_equal(rec[2] | (rec[3] << 8), 0, "ok starts 0");
		zassert_equal(rec[4] | (rec[5] << 8), 0, "fail starts 0");
	}

	/* Live counters: successes on the first map channel show in its record. */
	uint8_t ch0 = allowed_channels[0];

	for (int i = 0; i < 5; i++) {
		(void)remappr_chanmap_record(&hub.chanmap, ch0, true);
	}
	(void)remappr_dongle_ns_link_stats(&hub, resp, sizeof(resp));
	zassert_equal(resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR + 2] |
		      (resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR + 3] << 8),
		      5, "ok counter live");

	/* Fail ch0 through a full window (5 OKs already in it -> 59/64 = 92 %%):
	 * its record shows the verdict,
	 * the map stays; a planned change shows in the flags, then in the map. */
	for (uint16_t i = 0; i < REMAPPR_CHANMAP_WINDOW_DEFAULT; i++) {
		(void)remappr_chanmap_record(&hub.chanmap, ch0, false);
	}
	(void)remappr_dongle_ns_link_stats(&hub, resp, sizeof(resp));
	zassert_equal(resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR + 1], 92, "last verdict");
	zassert_equal(resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR + REMAPPR_DONGLE_NS_CHAN_REC + 1],
		      REMAPPR_CHANMAP_NO_VERDICT, "not judged yet");
	zassert_equal(resp[2], 0, "no change on its own");
	zassert_equal(resp[7], 0, "no plan");

	zassert_equal(remappr_chanmap_plan_bad(&hub.chanmap), 1);
	(void)remappr_dongle_ns_link_stats(&hub, resp, sizeof(resp));
	zassert_equal(resp[7], REMAPPR_DONGLE_NS_LINK_F_PLAN, "plan rolling out");
	zassert_true(remappr_chanmap_plan_step(&hub.chanmap));
	(void)remappr_dongle_ns_link_stats(&hub, resp, sizeof(resp));
	zassert_equal(resp[2], 1, "map_gen bumped by the step");
	zassert_not_equal(resp[REMAPPR_DONGLE_NS_LINK_STATS_HDR],
			  ch0, "bad channel swapped out of slot 0");

	/* Undersized buffer refused. */
	zassert_equal(remappr_dongle_ns_link_stats(&hub, resp,
						   REMAPPR_DONGLE_NS_LINK_STATS_HDR),
		      REMAPPR_RP_EINVAL);

	remappr_hub_reset(&hub);
}

/* CHANGE_CHANNELS (§5.9 verb 0x0B): plans on the chanmap and replies with the
 * map being rolled out; nothing changes until the glue steps the plan. */
ZTEST(dongle_hub, test_change_channels)
{
	static struct remappr_hub hub;
	uint8_t resp[REMAPPR_DONGLE_NS_CHCH_HDR + REMAPPR_RADIO_HOP_MAX];
	const uint8_t bad_mode[] = {REMAPPR_DONGLE_CHCH_MODE_BAD};
	/* Slot 1 (8) and slot 5 (32) out, 62 and 50 in. */
	const uint8_t list[] = {REMAPPR_DONGLE_CHCH_MODE_LIST, 8,
				62, 2, 14, 20, 26, 38, 44, 50};
	const uint8_t want[] = {2, 62, 14, 20, 26, 50, 38, 44};

	hub_init(&hub);

	/* Nothing judged bad yet: planned 0, the current map, no plan. */
	int n = remappr_dongle_ns_change_channels(&hub, bad_mode, 1U, resp, sizeof(resp));

	zassert_equal(n, (int)(REMAPPR_DONGLE_NS_CHCH_HDR + 8U));
	zassert_equal(resp[0], 1, "reply format version");
	zassert_equal(resp[1], 0, "nothing to change");
	zassert_mem_equal(&resp[REMAPPR_DONGLE_NS_CHCH_HDR], allowed_channels, 8U);
	zassert_false(hub.chanmap.plan_active);

	n = remappr_dongle_ns_change_channels(&hub, list, sizeof(list), resp, sizeof(resp));
	zassert_equal(n, (int)(REMAPPR_DONGLE_NS_CHCH_HDR + 8U));
	zassert_equal(resp[1], 2, "two slots planned");
	zassert_equal(resp[2], 2, "map_gen once applied");
	zassert_equal(resp[3], 8, "map_count");
	zassert_mem_equal(&resp[REMAPPR_DONGLE_NS_CHCH_HDR], want, sizeof(want));
	zassert_equal(hub.chanmap.map[1], 8U, "not applied yet");

	while (remappr_chanmap_plan_step(&hub.chanmap)) {
	}
	zassert_mem_equal(hub.chanmap.map, want, sizeof(want));

	/* Malformed: no mode, unknown mode, a length that disagrees with n. */
	const uint8_t unknown[] = {7};
	const uint8_t short_list[] = {REMAPPR_DONGLE_CHCH_MODE_LIST, 8, 2, 14};

	zassert_equal(remappr_dongle_ns_change_channels(&hub, list, 0U, resp, sizeof(resp)),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_dongle_ns_change_channels(&hub, unknown, 1U, resp, sizeof(resp)),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_dongle_ns_change_channels(&hub, short_list, sizeof(short_list),
							resp, sizeof(resp)),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_dongle_ns_change_channels(&hub, bad_mode, 1U, resp, 4U),
		      REMAPPR_RP_EINVAL, "undersized buffer");

	remappr_hub_reset(&hub);
}

/* The hop map survives a dongle reboot: save, re-init from the seed, load. */
ZTEST(dongle_hub, test_chanmap_save_load)
{
	static struct remappr_hub hub;
	uint8_t blob[REMAPPR_HUB_CHANMAP_BLOB_MAX];
	const uint8_t list[] = {62, 2, 14, 20, 26, 38, 44, 50};

	hub_init(&hub);
	zassert_equal(remappr_chanmap_plan_list(&hub.chanmap, list, 8U), 2);
	while (remappr_chanmap_plan_step(&hub.chanmap)) {
	}

	struct remappr_chanmap before = hub.chanmap;
	int n = remappr_hub_chanmap_save(&hub, blob, sizeof(blob));

	zassert_equal(n, (int)(4U + ARRAY_SIZE(allowed_channels)));
	zassert_equal(remappr_hub_chanmap_save(&hub, blob, 4U), REMAPPR_RP_ENOSPC);

	remappr_hub_reset(&hub);
	hub_init(&hub);
	zassert_equal(remappr_hub_chanmap_load(&hub, blob, (size_t)n), REMAPPR_RP_OK);
	zassert_mem_equal(hub.chanmap.map, before.map, before.count);
	zassert_mem_equal(hub.chanmap.pool, before.pool, before.pool_count);
	zassert_equal(hub.chanmap.map_gen, before.map_gen);

	/* Wrong length / version, or a blob from a dongle with other channels. */
	zassert_equal(remappr_hub_chanmap_load(&hub, blob, (size_t)n - 1U), REMAPPR_RP_EINVAL);
	blob[0] = 9U;
	zassert_equal(remappr_hub_chanmap_load(&hub, blob, (size_t)n), REMAPPR_RP_EINVAL);
	blob[0] = 1U;
	blob[4] = 3U; /* not one of this dongle's channels */
	zassert_equal(remappr_hub_chanmap_load(&hub, blob, (size_t)n), REMAPPR_RP_EINVAL);
	zassert_mem_equal(hub.chanmap.map, before.map, before.count, "refused load keeps the map");

	remappr_hub_reset(&hub);
}

/* GET_PIPE_TABLE (§5.9 verb 0x09): the raw pipe table — a fixed record per pipe
 * 1..7 (bonded or not) + the pair-window header — so a host can diagnose an
 * incomplete bond / stuck reservation / control lease that LIST_NODES hides. */
/* §5.9 LIST_NODES / GET_NODE_INFO carry the node's PERSONALITY: a joystick
 * (radio device type 4) reads JOYSTICK_NODE (5), never DONGLE (4). The pipe
 * table keeps the raw device type its record documents. */
ZTEST(dongle_hub, test_relay_joystick_reads_as_joystick)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	uint8_t rec[REMAPPR_DONGLE_NS_NODE_REC];
	uint8_t table[REMAPPR_DONGLE_NS_PIPE_TABLE_HDR +
		      7U * REMAPPR_DONGLE_NS_PIPE_REC];

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_JOYSTICK);

	zassert_equal(remappr_hub_set_short_id(&hub, pipe, 0x0042),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_dongle_ns_list_nodes(&hub, rec, sizeof(rec)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(rec[2], REMAPPR_PERSONALITY_JOYSTICK_NODE, "list personality");
	zassert_equal(remappr_dongle_ns_get_node_info(&hub, 0x0042, rec,
						      sizeof(rec)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(rec[2], REMAPPR_PERSONALITY_JOYSTICK_NODE, "info personality");

	zassert_equal(remappr_dongle_ns_pipe_table(&hub, table, sizeof(table)),
		      (int)sizeof(table));

	const uint8_t *p = &table[REMAPPR_DONGLE_NS_PIPE_TABLE_HDR +
				  (pipe - REMAPPR_RADIO_PIPE_FIRST) *
					  REMAPPR_DONGLE_NS_PIPE_REC];

	zassert_equal(p[4], REMAPPR_RADIO_DEV_JOYSTICK, "pipe table device_type");

	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_pipe_table_encoding)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	static const uint8_t id_a[REMAPPR_PAIR_DEVICE_ID_LEN] = {0xAA, 1, 2,
								 3, 4, 5};
	uint8_t resp[REMAPPR_DONGLE_NS_PIPE_TABLE_HDR +
		     7U * REMAPPR_DONGLE_NS_PIPE_REC];
	const int need = (int)sizeof(resp);

	hub_init(&hub);

	/* Fresh hub: header shows a closed window, all 7 records empty. */
	zassert_equal(remappr_dongle_ns_pipe_table(&hub, resp, sizeof(resp)),
		      need);
	zassert_equal(resp[0], 1, "reply format version");
	zassert_equal(resp[1], 7, "record count");
	zassert_equal(resp[2], 0, "pair window closed");
	for (uint8_t i = 0; i < 7U; i++) {
		const uint8_t *rec = &resp[REMAPPR_DONGLE_NS_PIPE_TABLE_HDR +
					   i * REMAPPR_DONGLE_NS_PIPE_REC];

		zassert_equal(rec[0], REMAPPR_RADIO_PIPE_FIRST + i, "pipe id");
		zassert_equal(rec[1], 0, "no flags on an empty pipe");
		zassert_equal(rec[2] | (rec[3] << 8), 0, "short_id unassigned");
	}

	/* Pair one identified node -> its record reads bonded + has_id, with the
	 * device type and (once assigned) the short-id. */
	uint8_t pipe = pair_device_full(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD,
					id_a, 0U, NULL);

	zassert_equal(remappr_hub_set_short_id(&hub, pipe, 0x1234),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_dongle_ns_pipe_table(&hub, resp, sizeof(resp)),
		      need);

	const uint8_t *rec = &resp[REMAPPR_DONGLE_NS_PIPE_TABLE_HDR +
				   (pipe - REMAPPR_RADIO_PIPE_FIRST) *
					   REMAPPR_DONGLE_NS_PIPE_REC];

	zassert_equal(rec[0], pipe);
	zassert_true((rec[1] & REMAPPR_DONGLE_PIPE_F_BONDED) != 0, "bonded");
	zassert_true((rec[1] & REMAPPR_DONGLE_PIPE_F_HAS_ID) != 0, "has_id");
	zassert_true((rec[1] & REMAPPR_DONGLE_PIPE_F_CTRL_LEASED) == 0,
		     "no §6.4 lease");
	zassert_equal(rec[2] | (rec[3] << 8), 0x1234, "short_id");
	zassert_equal(rec[4], REMAPPR_RADIO_DEV_KEYBOARD, "device_type");
	zassert_equal(rec[6], REMAPPR_ORIGIN_NONE, "ctrl_owner unleased");

	/* A pipe the pairing FSM holds reserved shows in the header. */
	int reserved = remappr_hub_pair_window(&hub, true);

	zassert_true(reserved >= REMAPPR_RADIO_PIPE_FIRST);
	zassert_equal(remappr_dongle_ns_pipe_table(&hub, resp, sizeof(resp)),
		      need);
	zassert_equal(resp[2], 1, "pair window open");
	zassert_equal(resp[3], (uint8_t)reserved, "reserved pipe surfaced");

	/* Undersized buffer refused. */
	zassert_equal(remappr_dongle_ns_pipe_table(&hub, resp, (size_t)need - 1U),
		      REMAPPR_RP_EINVAL);

	remappr_pair_dev_reset(&dev.pair);
	remappr_hub_reset(&hub);
}

/* Distinct nodes keep distinct pipes; an unknown/zero id (a legacy node with no
 * device_id) never matches, so it always takes a fresh pipe (the pre-fix leak
 * persists only for nodes that cannot identify themselves — by construction). */
ZTEST(dongle_hub, test_distinct_ids_and_zero_id_no_reuse)
{
	static struct remappr_hub hub;
	static struct sim_dev da, db, dc;
	const uint8_t id_a[REMAPPR_PAIR_DEVICE_ID_LEN] = {1, 0, 0, 0, 0, 0};
	const uint8_t id_b[REMAPPR_PAIR_DEVICE_ID_LEN] = {2, 0, 0, 0, 0, 0};

	hub_init(&hub);

	uint8_t pa = pair_device_full(&hub, &da, REMAPPR_RADIO_DEV_KEYBOARD, id_a,
				      0U, NULL);
	uint8_t pb = pair_device_full(&hub, &db, REMAPPR_RADIO_DEV_KEYBOARD, id_b,
				      0U, NULL);

	zassert_not_equal(pa, pb, "different device_ids -> different pipes");

	/* No identity (NULL/zero id): must NOT match the other zero region, so each
	 * pairing consumes a fresh pipe. */
	uint8_t pz1 = pair_device(&hub, &dc, REMAPPR_RADIO_DEV_KEYBOARD);
	uint8_t pz2 = pair_device(&hub, &dc, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_not_equal(pz1, pz2, "zero id never matches -> fresh pipe each time");

	uint8_t resp[8 * REMAPPR_DONGLE_NS_NODE_REC];

	zassert_equal(remappr_dongle_ns_list_nodes(&hub, resp, sizeof(resp)),
		      4 * (int)REMAPPR_DONGLE_NS_NODE_REC, "four distinct bonds");

	remappr_pair_dev_reset(&da.pair);
	remappr_pair_dev_reset(&db.pair);
	remappr_pair_dev_reset(&dc.pair);
	remappr_hub_reset(&hub);
}

/* §5 master tracking: the node's election role rides the v3 PAIR_REQ into the
 * bond, the roster marks the master (F_MASTER + node_role byte), and the dongle
 * resolves which pipe is the master — preferring a CLUSTER_MAIN once a live
 * handover (the setter) promotes one. */
ZTEST(dongle_hub, test_master_role_tracking)
{
	static struct remappr_hub hub;
	static struct sim_dev dm, ds;
	const uint8_t id_m[REMAPPR_PAIR_DEVICE_ID_LEN] = {0xA1, 0, 0, 0, 0, 0};
	const uint8_t id_s[REMAPPR_PAIR_DEVICE_ID_LEN] = {0xB2, 0, 0, 0, 0, 0};
	struct remappr_hub_bond bond_m;
	uint8_t rec[REMAPPR_DONGLE_NS_NODE_REC];

	hub_init(&hub);

	/* No bond yet -> no master. */
	zassert_equal(remappr_hub_coordinator_pipe(&hub), REMAPPR_RP_EINVAL,
		      "no master before any node pairs");
	zassert_true(remappr_dongle_ns_get_coordinator(&hub, rec, sizeof(rec)) < 0,
		     "GET_MASTER fails with no master");

	/* Pair a standalone-main node (the master) and a follower. The role rides
	 * the v3 PAIR_REQ end-to-end into the stored bond. */
	uint8_t pm = pair_device_full(&hub, &dm, REMAPPR_RADIO_DEV_KEYBOARD, id_m,
				      ROLE_STANDALONE_MAIN, &bond_m);
	uint8_t ps = pair_device_full(&hub, &ds, REMAPPR_RADIO_DEV_KEYBOARD, id_s,
				      ROLE_FOLLOWER, NULL);

	zassert_equal(bond_m.node_role, ROLE_STANDALONE_MAIN,
		      "role rode the PAIR_REQ into the bond");

	/* The master's record: node_role byte set + F_MASTER flag. */
	zassert_equal(remappr_dongle_ns_get_node_info(&hub, pm, rec, sizeof(rec)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(rec[14], ROLE_STANDALONE_MAIN, "record carries node_role");
	zassert_true((rec[4] & REMAPPR_DONGLE_NODE_F_MASTER) != 0U,
		     "master node flags F_MASTER");

	/* The follower's record: role present, but NOT flagged master. */
	zassert_equal(remappr_dongle_ns_get_node_info(&hub, ps, rec, sizeof(rec)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(rec[14], ROLE_FOLLOWER);
	zassert_true((rec[4] & REMAPPR_DONGLE_NODE_F_MASTER) == 0U,
		     "follower is not the master");

	/* The dongle resolves the master pipe; GET_MASTER returns its record. */
	zassert_equal(remappr_hub_coordinator_pipe(&hub), (int)pm);
	zassert_equal(remappr_dongle_ns_get_coordinator(&hub, rec, sizeof(rec)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(rec[3], pm, "GET_MASTER record is the master's pipe");

	/* Live handover: promote the follower to CLUSTER_MAIN via the setter. A
	 * CLUSTER_MAIN outranks a STANDALONE_MAIN, so the master moves to it. */
	zassert_equal(remappr_hub_node_set_role(&hub, ps, ROLE_CLUSTER_MAIN),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_hub_coordinator_pipe(&hub), (int)ps,
		      "CLUSTER_MAIN outranks STANDALONE_MAIN");

	/* The setter rejects a bad/unbonded pipe (pipe 0 is the pairing pipe). */
	zassert_equal(remappr_hub_node_set_role(&hub, 0U, ROLE_CLUSTER_MAIN),
		      REMAPPR_RP_EINVAL);

	remappr_pair_dev_reset(&dm.pair);
	remappr_pair_dev_reset(&ds.pair);
	remappr_hub_reset(&hub);
}

/* §17 re-pair fast-path: remappr_hub_revoke seals a REVOKE only toward an ONLINE
 * (session-up) node — an unbonded or not-yet-resumed pipe has no session to seal
 * under and must be rejected (the node re-arms via its own fallback instead). */
ZTEST(dongle_hub, test_revoke_requires_live_session)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Bonded but not yet resumed: no session -> cannot seal a REVOKE. */
	zassert_equal(remappr_hub_revoke(&hub, pipe, &out), REMAPPR_RP_EINVAL,
		      "revoke needs a live session");

	/* After a resume the session is up -> a sealed REVOKE report is emitted. */
	resume_session(&hub, &dev, pipe);
	zassert_equal(remappr_hub_revoke(&hub, pipe, &out), REMAPPR_HUB_ACT_TX);
	zassert_equal(out.tx_pipe, pipe);

	struct remappr_radio_view v;

	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v), REMAPPR_RP_OK);
	zassert_equal(v.report, REMAPPR_RADIO_REPORT_REVOKE, "it is a REVOKE frame");

	/* An unbonded pipe is rejected outright. */
	zassert_equal(remappr_hub_revoke(&hub, 6, &out), REMAPPR_RP_EINVAL);

	remappr_session_reset(&dev.session);
	remappr_pair_dev_reset(&dev.pair);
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
				       1, NULL, 0U, payload, sizeof(payload));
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

/* ==========================================================================
 * RUCP control relay (§6) — pure logic: tx_control, pending map, DONGLE
 * namespace encoder, short-id routing, route decision.
 * ========================================================================== */

/* A small recognizable RUCP 0xE2 frame (opaque to the hub; round-trip verbatim). */
static void make_e2_frame(uint8_t *f, size_t *len, uint8_t ns, uint8_t rid,
			  uint16_t target)
{
	f[0] = REMAPPR_HUB_UNIVERSAL_TAG;
	f[1] = 2;                 /* uch_version */
	f[2] = ns;
	f[3] = 0;                 /* flags */
	f[4] = rid;
	f[5] = (uint8_t)(target & 0xFF);
	f[6] = (uint8_t)(target >> 8);
	f[7] = 0;
	f[8] = 0;                 /* reserved hi */
	f[9] = 0x01;              /* inner cmd */
	f[10] = 0x42;             /* inner seq */
	f[11] = 0;
	f[12] = 0;
	*len = 13;
}

ZTEST(dongle_hub, test_relay_short_id_routing)
{
	struct remappr_hub hub;
	struct sim_dev d1, d2;

	hub_init(&hub);
	uint8_t p1 = pair_device(&hub, &d1, REMAPPR_RADIO_DEV_KEYBOARD);
	uint8_t p2 = pair_device(&hub, &d2, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, p1, 0x0007), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_set_short_id(&hub, p2, 0x0009), REMAPPR_RP_OK);

	zassert_equal(remappr_hub_short_id_to_pipe(&hub, 0x0007), (int)p1);
	zassert_equal(remappr_hub_short_id_to_pipe(&hub, 0x0009), (int)p2);
	zassert_true(remappr_hub_short_id_to_pipe(&hub, 0x0042) < 0, "unknown id");
	zassert_true(remappr_hub_short_id_to_pipe(&hub, 0x0000) < 0, "id 0 invalid");

	remappr_pair_dev_reset(&d1.pair);
	remappr_pair_dev_reset(&d2.pair);
	remappr_hub_reset(&hub);
}

/* A bond restored at init carries its short-id, so the relay can route to it
 * across a reboot without re-pairing (Task 2: short_id NVS persistence). */
ZTEST(dongle_hub, test_relay_short_id_restored_from_bond)
{
	struct remappr_hub hub;
	const struct remappr_hub_bond bonds[] = {
		{ .pipe = 2, .device_type = REMAPPR_RADIO_DEV_KEYBOARD,
		  .short_id = 0x0042, .ltk = { 0 } },
		{ .pipe = 5, .device_type = REMAPPR_RADIO_DEV_KEYBOARD,
		  .short_id = 0x0000, .ltk = { 0 } }, /* legacy bond: unassigned */
	};

	zassert_equal(remappr_hub_init(&hub, &hub_cfg, allowed_channels,
				       ARRAY_SIZE(allowed_channels), 8U, bonds,
				       ARRAY_SIZE(bonds)),
		      REMAPPR_RP_OK);

	zassert_equal(remappr_hub_short_id_to_pipe(&hub, 0x0042), 2,
		      "restored short_id routes to its pipe");
	zassert_true(remappr_hub_short_id_to_pipe(&hub, 0x0000) < 0,
		     "unassigned (legacy) bond is not addressable");

	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_relay_tx_control_roundtrip)
{
	struct remappr_hub hub;
	struct sim_dev dev;

	hub_init(&hub);
	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &dev, pipe);
	zassert_true(hub.pipe[pipe].session_up, "session up after resume");

	uint8_t frame[16];
	size_t flen;

	make_e2_frame(frame, &flen, 0x00, 0x11, 0x0007);

	struct remappr_hub_out out;
	int act = remappr_hub_tx_control(&hub, pipe, frame, flen, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_TX, "tx_control -> ACT_TX");
	zassert_equal(out.tx_pipe, pipe);

	/* The built packet is a CTRL report. */
	struct remappr_radio_view v;

	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v), REMAPPR_RP_OK);
	zassert_equal(v.report, REMAPPR_RADIO_REPORT_CTRL, "CTRL report");

	/* The node (sim device) opens it: 0xE2 frame recovered VERBATIM (§6.2). */
	uint8_t buf[REMAPPR_RADIO_PKT_MAX];

	memcpy(buf, out.tx, out.tx_len);
	zassert_equal(remappr_session_open(&dev.session, REMAPPR_SESSION_CTRL, buf,
					   out.tx_len, &v, 0U, NULL),
		      REMAPPR_RC_OK, "node opens the sealed CTRL");
	zassert_equal((size_t)v.payload_len, flen,
		      "payload length matches the 0xE2 frame");
	zassert_mem_equal(&buf[v.payload_off], frame, flen,
			  "0xE2 frame rides the CTRL payload verbatim");

	remappr_session_reset(&dev.session);
	remappr_pair_dev_reset(&dev.pair);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_relay_tx_control_rejects)
{
	struct remappr_hub hub;
	struct sim_dev dev;

	hub_init(&hub);

	uint8_t frame[80];
	size_t flen;

	make_e2_frame(frame, &flen, 0, 1, 7);

	struct remappr_hub_out out;

	/* Unbonded pipe -> EINVAL. */
	zassert_true(remappr_hub_tx_control(&hub, REMAPPR_RADIO_PIPE_FIRST, frame,
					    flen, &out) < 0,
		     "unbonded -> error");

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Bonded but no resumed session -> EINVAL. */
	zassert_false(hub.pipe[pipe].session_up, "no session yet");
	zassert_true(remappr_hub_tx_control(&hub, pipe, frame, flen, &out) < 0,
		     "no session -> error");

	resume_session(&hub, &dev, pipe);

	/* Oversize (> REMAPPR_RADIO_CTRL_MAX) -> ETOOLONG. */
	zassert_equal(remappr_hub_tx_control(&hub, pipe, frame,
					     REMAPPR_RADIO_CTRL_MAX + 1, &out),
		      REMAPPR_RP_ETOOLONG, "oversize rejected");

	remappr_session_reset(&dev.session);
	remappr_pair_dev_reset(&dev.pair);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_relay_pending_map)
{
	struct remappr_hub hub;

	hub_init(&hub);

	/* add + match round-trip (ns is opaque to the hub: any value, echoed back
	 * only on the synthetic-timeout reply; 0x01 = KEYBOARD here). */
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7, 0x10,
					      0x01, 0),
		      REMAPPR_RP_OK);

	uint8_t reply[16];
	size_t rlen;

	make_e2_frame(reply, &rlen, 0, 0x10, 7); /* request_id 0x10 in cleartext UCH */

	/* Stub: bind pipe 3 -> short-id 7 by hand (bonded flag + short_id). */
	hub.pipe[3].bonded = true;
	hub.pipe[3].short_id = 7;

	uint8_t origin = 0xFF;

	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin),
		      REMAPPR_RP_OK, "reply matches pending");
	zassert_equal(origin, REMAPPR_ORIGIN_USB);
	/* Matched entry is cleared -> a second match fails. */
	zassert_true(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin) < 0,
		     "no double match");

	/* target_node is part of the key: same request_id, different node. */
	hub.pipe[4].bonded = true;
	hub.pipe[4].short_id = 9;
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7, 0x20,
					      0x00, 0),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 9, 0x20,
					      0x00, 0),
		      REMAPPR_RP_OK);
	make_e2_frame(reply, &rlen, 0, 0x20, 9);
	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 4, &origin),
		      REMAPPR_RP_OK, "node-9 reply matches the node-9 slot");
	/* node-7 slot for request_id 0x20 is still pending. */
	make_e2_frame(reply, &rlen, 0, 0x20, 7);
	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin),
		      REMAPPR_RP_OK, "node-7 slot untouched by the node-9 reply");

	/* Fire-and-forget request_id 0xFF is never tabled. */
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7,
					      REMAPPR_HUB_REQUEST_ID_NONE, 0x00, 0),
		      REMAPPR_RP_OK);
	make_e2_frame(reply, &rlen, 0, REMAPPR_HUB_REQUEST_ID_NONE, 7);
	zassert_true(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin) < 0,
		     "0xFF never matches (not tabled)");

	remappr_hub_reset(&hub);
}

/* A §9.2 FRAG chain shares ONE request_id across all its frames; the relay must
 * keep the pending entry alive across every fragment (FRAG_MORE set) and retire it
 * only on the final frame. Retiring on the first frame — the old behavior — dropped
 * fragments 2..N as unsolicited: why a relayed multi-frame read (GET_KEY_LAYOUT)
 * never completed over the dongle. */
ZTEST(dongle_hub, test_relay_pending_clash)
{
	struct remappr_hub hub;

	hub_init(&hub);
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_SELF, 7, 0xFE,
					      0x00, 0),
		      REMAPPR_RP_OK);
	zassert_true(remappr_hub_pending_clash(&hub, REMAPPR_ORIGIN_USB, 7, 0xFE),
		     "host id clashes with the dongle's own ask");
	zassert_false(remappr_hub_pending_clash(&hub, REMAPPR_ORIGIN_SELF, 7, 0xFE),
		      "own retransmit is a dedupe, not a clash");
	zassert_false(remappr_hub_pending_clash(&hub, REMAPPR_ORIGIN_USB, 9, 0xFE),
		      "other node");
	zassert_false(remappr_hub_pending_clash(&hub, REMAPPR_ORIGIN_USB, 7, 0x10),
		      "other id");
}

ZTEST(dongle_hub, test_relay_frag_chain_keeps_pending)
{
	struct remappr_hub hub;

	hub_init(&hub);
	hub.pipe[3].bonded = true;
	hub.pipe[3].short_id = 7;

	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7, 0x30,
					      0x01, 0),
		      REMAPPR_RP_OK);

	uint8_t reply[16];
	size_t rlen;
	uint8_t origin = 0xFF;

	/* Fragments 1..3 carry FRAG_MORE: each routes home, the entry stays pending. */
	for (int i = 0; i < 3; i++) {
		make_e2_frame(reply, &rlen, 0x01, 0x30, 7);
		reply[REMAPPR_HUB_F_FLAGS] = REMAPPR_HUB_UCH_FLAG_FRAG_MORE;
		zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin),
			      REMAPPR_RP_OK, "fragment %d routes home", i);
		zassert_equal(origin, REMAPPR_ORIGIN_USB, "origin echoed per fragment");
	}

	/* Final frame: no FRAG_MORE -> matches AND retires the entry. */
	make_e2_frame(reply, &rlen, 0x01, 0x30, 7);
	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin),
		      REMAPPR_RP_OK, "last fragment routes home");

	/* Entry retired -> a late/duplicate frame for that request_id is now dropped. */
	zassert_true(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin) < 0,
		     "pending retired only after the last fragment");

	remappr_hub_reset(&hub);
}

/* A coordinator answers CLUSTER.RELAY with one reply per member frame on the same
 * request_id: the entry stays while the member frame says more follow. */
ZTEST(dongle_hub, test_relay_cluster_member_chain_keeps_pending)
{
	struct remappr_hub hub;
	uint8_t reply[32] = {0};
	uint8_t origin = 0xFF;
	/* tag | UCH | cmd RELAY, seq, OK, 0, u16 len | member frame (tag | UCH ...) */
	const size_t at = 1U + REMAPPR_HUB_UCH_LEN + 6U;
	const size_t rlen = at + 1U + REMAPPR_HUB_UCH_LEN;

	hub_init(&hub);
	hub.pipe[3].bonded = true;
	hub.pipe[3].short_id = 7;
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7, 0x30, 0x0C, 0),
		      REMAPPR_RP_OK);

	reply[0] = REMAPPR_HUB_UNIVERSAL_TAG;
	reply[REMAPPR_HUB_F_NS] = 0x0C;
	reply[REMAPPR_HUB_F_FLAGS] = 0x01; /* a whole outer reply */
	reply[REMAPPR_HUB_F_REQUEST_ID] = 0x30;
	reply[1U + REMAPPR_HUB_UCH_LEN] = 0x07; /* CLUSTER.RELAY */
	reply[at] = REMAPPR_HUB_UNIVERSAL_TAG;
	reply[at + REMAPPR_HUB_F_FLAGS] = 0x01 | REMAPPR_HUB_UCH_FLAG_FRAG_MORE;

	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin), REMAPPR_RP_OK,
		      "member frame 2 still routes home");

	reply[at + REMAPPR_HUB_F_FLAGS] = 0x01; /* the member's last frame */
	zassert_equal(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin), REMAPPR_RP_OK);
	zassert_true(remappr_hub_match_reply(&hub, reply, rlen, 3, &origin) < 0,
		     "retired after the member's last frame");
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_relay_pending_full_and_expire)
{
	struct remappr_hub hub;
	struct remappr_hub_pending exp[REMAPPR_HUB_PENDING_MAX];

	hub_init(&hub);

	/* Fill the table (distinct request_ids, same node; ns 0x05 = LIGHTING). */
	for (uint8_t i = 0; i < REMAPPR_HUB_PENDING_MAX; i++) {
		zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7,
						      (uint8_t)(i + 1), 0x05, 100),
			      REMAPPR_RP_OK);
	}
	/* One more -> ENOSPC (caller synthesizes host ERR_STATE). */
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7, 0x80,
					      0x05, 100),
		      REMAPPR_RP_ENOSPC);

	/* Nothing expired before the deadline. */
	zassert_equal(remappr_hub_pending_expire(&hub, 100 + 999, exp,
						 ARRAY_SIZE(exp)),
		      0, "none expired pre-deadline");

	/* All expire at deadline (100 + 1000). */
	size_t n = remappr_hub_pending_expire(&hub, 100 + REMAPPR_HUB_RELAY_TIMEOUT_MS,
					      exp, ARRAY_SIZE(exp));

	zassert_equal(n, REMAPPR_HUB_PENDING_MAX, "all expired");
	zassert_equal(exp[0].origin, REMAPPR_ORIGIN_USB);
	zassert_equal(exp[0].target_node, 7);
	zassert_equal(exp[0].ns, 0x05, "ns rides the expired entry for the synth reply");

	/* Table is empty again -> add succeeds. */
	zassert_equal(remappr_hub_pending_add(&hub, REMAPPR_ORIGIN_USB, 7, 1, 0x00, 0),
		      REMAPPR_RP_OK);

	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_relay_dongle_ns_list)
{
	struct remappr_hub hub;
	struct sim_dev d1, d2;

	hub_init(&hub);

	uint8_t resp[64];

	/* Empty: no bonds -> 0 bytes. */
	zassert_equal(remappr_dongle_ns_list_nodes(&hub, resp, sizeof(resp)), 0,
		      "no nodes");

	uint8_t p1 = pair_device(&hub, &d1, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &d1, p1);
	zassert_equal(remappr_hub_set_short_id(&hub, p1, 0x0007), REMAPPR_RP_OK);
	uint8_t p2 = pair_device(&hub, &d2, REMAPPR_RADIO_DEV_MOUSE);

	zassert_equal(remappr_hub_set_short_id(&hub, p2, 0x0009), REMAPPR_RP_OK);

	int n = remappr_dongle_ns_list_nodes(&hub, resp, sizeof(resp));

	zassert_equal(n, 2 * (int)REMAPPR_DONGLE_NS_NODE_REC, "two records");

	/* First record = pipe p1 (short_id 7): the resume frame armed failsafe AND
	 * brought the session up -> online(0x1)+bonded(0x2)+secured(0x4) = 0x7. */
	const uint8_t *r = resp;

	zassert_equal(r[0] | (r[1] << 8), 0x0007, "short_id");
	zassert_equal(r[2], REMAPPR_PERSONALITY_KEYBOARD_NODE, "personality");
	zassert_equal(r[3], p1, "pipe");
	zassert_equal(r[4], 0x7, "flags online+bonded+secured (p1 live & resumed)");
	zassert_equal(r[5], 0x00, "hop_count defaults 0");
	zassert_equal(r[6], 0x00, "rssi defaults 0 (unknown)");
	zassert_equal(r[13], 0xFF, "battery defaults 0xFF (unknown)");

	/* Second record = pipe p2 (short_id 9): paired only -> never heard on its
	 * bonded pipe, so failsafe is unarmed -> bonded bit only (offline). */
	r = &resp[REMAPPR_DONGLE_NS_NODE_REC];
	zassert_equal(r[0] | (r[1] << 8), 0x0009, "short_id");
	zassert_equal(r[2], REMAPPR_PERSONALITY_MOUSE_NODE, "personality");
	zassert_equal(r[4] & 0x2, 0x2, "bonded bit set");
	zassert_equal(r[4] & 0x1, 0x0, "p2 never heard -> offline");
	zassert_equal(r[4] & 0x4, 0x0, "p2 no session -> not secured");

	/* GET_NODE_INFO hit + miss. */
	uint8_t one[REMAPPR_DONGLE_NS_NODE_REC];

	zassert_equal(remappr_dongle_ns_get_node_info(&hub, 0x0009, one,
						      sizeof(one)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(one[0] | (one[1] << 8), 0x0009);
	zassert_true(remappr_dongle_ns_get_node_info(&hub, 0x00FF, one,
						     sizeof(one)) < 0,
		     "unknown node -> error");

	remappr_session_reset(&d1.session);
	remappr_pair_dev_reset(&d1.pair);
	remappr_pair_dev_reset(&d2.pair);
	remappr_hub_reset(&hub);
}

/* The fix: §5.9 "online" tracks radio liveness (failsafe), NOT the crypto
 * session. A bonded node heard on its pipe reads online before it ever resumes
 * (so the app can show + reach it); a node whose session is up but that has
 * gone silent past the failsafe reads offline and never lies "secured". */
ZTEST(dongle_hub, test_relay_online_tracks_liveness_not_session)
{
	struct remappr_hub hub;
	struct sim_dev d1, d2;
	struct remappr_hub_out out;
	uint8_t resp[REMAPPR_DONGLE_NS_NODE_REC];

	hub_init(&hub);

	/* d1: bonded + heard on its pipe but NOT resumed. A raw (unsealed) input
	 * frame is rejected for want of a session, yet it still arms failsafe
	 * (§15: any rx is liveness) -> online, but not secured. */
	uint8_t p1 = pair_device(&hub, &d1, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, p1, 0x0021), REMAPPR_RP_OK);

	uint8_t kbd[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0, kbd,
				      sizeof(kbd), pkt, sizeof(pkt), NULL);

	zassert_true(len > 0);
	zassert_equal(remappr_hub_rx(&hub, p1, pkt, (size_t)len, 1U, 1000U, &out),
		      REMAPPR_RP_EINVAL, "input before session is rejected");
	zassert_false(hub.pipe[p1].session_up, "still no session");

	zassert_equal(remappr_dongle_ns_list_nodes(&hub, resp, sizeof(resp)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(resp[4] & 0x1, 0x1, "heard -> online despite no session");
	zassert_equal(resp[4] & 0x4, 0x0, "no session -> not secured");

	/* d2 on a second pipe: resume (session up + heard at now_us 0), then go
	 * silent. A gap past the 100 ms HID failsafe is an all-keys-up flap, NOT
	 * a disconnect — the roster keeps the node online (ordinary idle RF loss
	 * opens such gaps ~1/s). Only silence past the roster horizon takes it
	 * offline; session_up stays set by design throughout, but once liveness
	 * lapses secured is masked off. */
	uint8_t p2 = pair_device(&hub, &d2, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, p2, 0x0022), REMAPPR_RP_OK);
	resume_session(&hub, &d2, p2);
	zassert_true(hub.pipe[p2].session_up, "session up after resume");

	(void)remappr_hub_tick(&hub, REMAPPR_RADIO_FAILSAFE_US_DEFAULT, &out);
	zassert_true(hub.pipe[p2].session_up, "session survives a failsafe flap");

	zassert_equal(remappr_dongle_ns_get_node_info(&hub, 0x0022, resp,
						      sizeof(resp)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(resp[4] & 0x1, 0x1, "HID flap is not a disconnect");
	zassert_equal(resp[4] & 0x4, 0x4, "secured rides the flap out");

	(void)remappr_hub_tick(&hub, REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT, &out);
	zassert_true(hub.pipe[p2].session_up, "session still kept by design");

	zassert_equal(remappr_dongle_ns_get_node_info(&hub, 0x0022, resp,
						      sizeof(resp)),
		      (int)REMAPPR_DONGLE_NS_NODE_REC);
	zassert_equal(resp[4] & 0x1, 0x0, "silent past roster horizon -> offline");
	zassert_equal(resp[4] & 0x4, 0x0, "offline masks secured (no stale)");
	zassert_equal(resp[4] & 0x2, 0x2, "still bonded");

	remappr_session_reset(&d2.session);
	remappr_pair_dev_reset(&d1.pair);
	remappr_pair_dev_reset(&d2.pair);
	remappr_hub_reset(&hub);
}

/* usb-ids plan 12.6: the dongle asks a secured node for its UID once, then
 * lists it in its identity block with the node's personality and state. */
ZTEST(dongle_hub, test_node_uid_roster)
{
	struct remappr_hub hub;
	struct sim_dev d1, d2;
	struct remappr_identity_node nodes[4];
	const uint8_t uid[REMAPPR_NODE_UID_LEN] = {1, 2, 3, 4, 5, 6, 7, 8};

	hub_init(&hub);
	uint8_t p1 = pair_device(&hub, &d1, REMAPPR_RADIO_DEV_MOUSE);
	uint8_t p2 = pair_device(&hub, &d2, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, p1, 0x0031), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_set_short_id(&hub, p2, 0x0032), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_uid_wanted(&hub, 0), -1, "no session yet: nobody to ask");

	resume_session(&hub, &d1, p1);
	zassert_equal(remappr_hub_uid_wanted(&hub, 0), p1);
	zassert_equal(remappr_hub_uid_wanted(&hub, (uint8_t)BIT(p1)), -1, "asked already");
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 0U,
		      "a node without a UID is not listed");

	zassert_equal(remappr_hub_set_node_uid(&hub, p1, uid), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_uid_wanted(&hub, 0), -1, "known now");
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 1U);
	zassert_mem_equal(nodes[0].uid, uid, sizeof(uid));
	zassert_equal(nodes[0].personality, REMAPPR_PERSONALITY_MOUSE_NODE);
	zassert_equal(nodes[0].state, BIT(REMAPPR_WIRE_IDN_ONLINE) | BIT(REMAPPR_WIRE_IDN_SECURED));
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, 0), 0U, "respects cap");

	/* Silent past the roster horizon: still listed, as offline. */
	struct remappr_hub_out out;

	(void)remappr_hub_tick(&hub, REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT, &out);
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 1U);
	zassert_equal(nodes[0].state, 0, "offline");

	/* An unbonded pipe forgets its UID; a stale set is refused. */
	zassert_equal(remappr_hub_unbond(&hub, p1), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 0U);
	zassert_equal(remappr_hub_set_node_uid(&hub, p1, uid), REMAPPR_RP_EINVAL);

	remappr_session_reset(&d1.session);
	remappr_pair_dev_reset(&d1.pair);
	remappr_pair_dev_reset(&d2.pair);
	remappr_hub_reset(&hub);

	/* A stored UID comes back with its bond. */
	const struct remappr_hub_bond bonds[] = {
		{.pipe = 3, .device_type = REMAPPR_RADIO_DEV_KEYBOARD, .short_id = 3,
		 .uid = {9, 9, 9, 9, 9, 9, 9, 9}, .uid_known = true},
		{.pipe = 4, .device_type = REMAPPR_RADIO_DEV_KEYBOARD, .short_id = 4},
	};

	zassert_equal(remappr_hub_init(&hub, &hub_cfg, allowed_channels,
				       ARRAY_SIZE(allowed_channels), 8U, bonds,
				       ARRAY_SIZE(bonds)),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 1U);
	zassert_mem_equal(nodes[0].uid, bonds[0].uid, REMAPPR_NODE_UID_LEN);
	zassert_equal(nodes[0].personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
#if REMAPPR_HUB_NODE_MEMBERS > 0
	/* Each loaded node is asked once: its reply says if it coordinates. */
	zassert_equal(hub.coord_pipes, (uint8_t)(BIT(3) | BIT(4)));
#endif
	remappr_hub_reset(&hub);
}

#if REMAPPR_HUB_NODE_MEMBERS > 0
/* A node that coordinates a cluster lists its members in its identity block;
 * the dongle keeps them, lists them after its nodes while that node is
 * secured, and asks the coordinator again each round. */
ZTEST(dongle_hub, test_node_cluster_members)
{
	struct remappr_hub hub;
	struct sim_dev d1;
	struct remappr_identity_node nodes[8];
	const uint8_t uid[REMAPPR_NODE_UID_LEN] = {1, 2, 3, 4, 5, 6, 7, 8};
	const uint8_t member_state = BIT(REMAPPR_WIRE_IDN_ONLINE) |
				     BIT(REMAPPR_WIRE_IDN_SECURED) | BIT(REMAPPR_WIRE_IDN_MEMBER);
	struct remappr_identity id = {
		.personality = 1, .uid_len = 8, .uid = {1, 2, 3, 4, 5, 6, 7, 8},
		.flags = BIT(REMAPPR_WIRE_IDF_COORDINATOR), .node_count = 2};
	uint8_t block[REMAPPR_IDENTITY_MAX_LEN];

	id.nodes[0] = (struct remappr_identity_node){
		.uid = {0xA1}, .personality = 1, .state = member_state, .short_id = 2};
	/* Not a member: never copied. */
	id.nodes[1] = (struct remappr_identity_node){.uid = {0xB2}, .personality = 2};
	int blen = remappr_identity_encode(&id, block, sizeof(block));

	zassert_true(blen > 0);
	hub_init(&hub);
	uint8_t p1 = pair_device(&hub, &d1, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, p1, 0x0031), REMAPPR_RP_OK);
	resume_session(&hub, &d1, p1);
	zassert_equal(remappr_hub_set_node_uid(&hub, p1, uid), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_uid_wanted(&hub, 0), -1, "uid known, not a coordinator yet");

	zassert_equal(remappr_hub_set_node_members(&hub, p1, block, (size_t)blen),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_hub_uid_wanted(&hub, 0), p1, "a coordinator is asked again");
	zassert_equal(remappr_hub_uid_wanted(&hub, (uint8_t)BIT(p1)), -1, "unless asked");
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 2U);
	zassert_mem_equal(nodes[0].uid, uid, sizeof(uid), "the node first");
	zassert_equal(nodes[1].uid[0], 0xA1, "then its member");
	zassert_equal(nodes[1].personality, 1);
	zassert_equal(nodes[1].state, member_state);
	zassert_equal(nodes[1].short_id, 2, "the member's cluster short-id");
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, 1), 1U, "respects cap");

	/* The node offline: its members are not listed. */
	struct remappr_hub_out out;

	(void)remappr_hub_tick(&hub, REMAPPR_RADIO_ROSTER_LIVE_US_DEFAULT, &out);
	zassert_equal(remappr_hub_identity_nodes(&hub, nodes, ARRAY_SIZE(nodes)), 1U);

	/* No longer a coordinator, no members: not asked again, none listed. */
	id.flags = 0U;
	id.node_count = 0U;
	blen = remappr_identity_encode(&id, block, sizeof(block));
	zassert_equal(remappr_hub_set_node_members(&hub, p1, block, (size_t)blen),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_hub_uid_wanted(&hub, 0), -1);
	zassert_equal(hub.node_member_n[p1], 0U);

	/* A broken block or an unbonded pipe is refused. */
	block[0] = 'X';
	zassert_equal(remappr_hub_set_node_members(&hub, p1, block, (size_t)blen),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_hub_set_node_members(&hub, 5, block, (size_t)blen),
		      REMAPPR_RP_EINVAL);
	remappr_session_reset(&d1.session);
	remappr_pair_dev_reset(&d1.pair);
	remappr_hub_reset(&hub);
}
#endif

/* The dongle's own GET_IDENTITY reply: rebuilt from a FRAG chain or taken
 * whole, the UID found; an error status or a broken block gives up. */
ZTEST(dongle_hub, test_node_uid_reply)
{
	const struct remappr_identity id = {
		.personality = 1, .uid_len = 8, .uid = {7, 7, 7, 7, 1, 2, 3, 4},
		.has_fw_version = true, .has_config_version = true};
	uint8_t inner[6 + REMAPPR_IDENTITY_MAX_LEN] = {0x0C, 0x01, 0 /* OK */};
	const int blen = remappr_identity_encode(&id, &inner[6], REMAPPR_IDENTITY_MAX_LEN);

	zassert_true(blen > 30);
	inner[4] = (uint8_t)blen;
	const size_t ilen = 6U + (size_t)blen;

	/* Two fragments: FIRST|MORE with 20 inner bytes, then the rest. */
	uint8_t f[1 + REMAPPR_HUB_UCH_LEN + sizeof(inner)];
	size_t flen;
	struct remappr_hub_uid_rx rx = {0};
	uint8_t uid[REMAPPR_NODE_UID_LEN];

	make_e2_frame(f, &flen, 0, 0x7E, 1);
	f[3] = REMAPPR_WIRE_UCH_FLAG_FRAG_FIRST | REMAPPR_HUB_UCH_FLAG_FRAG_MORE;
	memcpy(&f[9], inner, 20);
	zassert_equal(remappr_hub_uid_reply(&rx, f, 9 + 20, uid), 0, "more follows");
	f[3] = 0;
	memcpy(&f[9], &inner[20], ilen - 20U);
	zassert_equal(remappr_hub_uid_reply(&rx, f, 9 + ilen - 20U, uid), 1);
	zassert_mem_equal(uid, id.uid, sizeof(uid));

	/* One frame, no flags. */
	rx = (struct remappr_hub_uid_rx){0};
	memcpy(&f[9], inner, ilen);
	zassert_equal(remappr_hub_uid_reply(&rx, f, 9 + ilen, uid), 1);

	/* Older firmware: ERR_CMD, no data. */
	rx = (struct remappr_hub_uid_rx){0};
	f[11] = 0x02;
	zassert_equal(remappr_hub_uid_reply(&rx, f, 9 + 6, uid), REMAPPR_RP_EINVAL);

	/* A damaged block. */
	rx = (struct remappr_hub_uid_rx){0};
	memcpy(&f[9], inner, ilen);
	f[9 + ilen - 1U] ^= 1U;
	zassert_equal(remappr_hub_uid_reply(&rx, f, 9 + ilen, uid), REMAPPR_RP_EINVAL);
}

/* P2: node telemetry (battery / hop / rssi) recorded by the radio glue is
 * surfaced verbatim in the §5.9 node directory; bad/unbonded pipes are rejected. */
ZTEST(dongle_hub, test_node_telemetry_setters)
{
	struct remappr_hub hub;
	struct sim_dev d1;

	hub_init(&hub);

	uint8_t p1 = pair_device(&hub, &d1, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, p1, 0x0011), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_node_set_battery(&hub, p1, 76, REMAPPR_BATTERY_FLAG_CHARGING),
		      REMAPPR_RP_OK);
	zassert_equal(remappr_hub_node_set_link(&hub, p1, 2, -55), REMAPPR_RP_OK);

	uint8_t resp[REMAPPR_DONGLE_NS_NODE_REC];
	int n = remappr_dongle_ns_list_nodes(&hub, resp, sizeof(resp));

	zassert_equal(n, (int)REMAPPR_DONGLE_NS_NODE_REC, "one record");
	zassert_equal(resp[5], 2, "hop_count surfaced");
	zassert_equal((int8_t)resp[6], -55, "rssi surfaced");
	zassert_equal(resp[13], 76, "battery surfaced");
	zassert_true(resp[4] & REMAPPR_DONGLE_NODE_F_CHARGING, "charging surfaced");

	/* Bad pipe / NULL hub rejected, leaving the directory untouched. */
	zassert_equal(remappr_hub_node_set_battery(&hub, 0, 50, 0U),
		      REMAPPR_RP_EINVAL, "pipe 0 invalid");
	zassert_equal(remappr_hub_node_set_link(NULL, p1, 0, 0),
		      REMAPPR_RP_EINVAL, "null hub");

	remappr_pair_dev_reset(&d1.pair);
	remappr_hub_reset(&hub);
}

ZTEST(dongle_hub, test_relay_route_decide)
{
	struct remappr_hub hub;
	struct sim_dev dev;
	struct remappr_dongle_route_out d;

	hub_init(&hub);
	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_hub_set_short_id(&hub, pipe, 0x0007), REMAPPR_RP_OK);

	uint8_t f[16];
	size_t flen;

	/* Non-0xE2 -> DROP. */
	f[0] = 0x01;
	zassert_equal(remappr_dongle_route_decide(&hub, f, 13, &d), REMAPPR_RP_OK);
	zassert_equal(d.kind, REMAPPR_ROUTE_DROP);

	/* DONGLE ns, target 0 -> LOCAL_NS. */
	make_e2_frame(f, &flen, 0x07 /*DONGLE*/, 0x01, 0x0000);
	zassert_equal(remappr_dongle_route_decide(&hub, f, flen, &d), REMAPPR_RP_OK);
	zassert_equal(d.kind, REMAPPR_ROUTE_LOCAL_NS);
	zassert_equal(d.ns, 0x07);

	/* target 7 (known) -> RELAY to its pipe. */
	make_e2_frame(f, &flen, 0x00, 0x05, 0x0007);
	zassert_equal(remappr_dongle_route_decide(&hub, f, flen, &d), REMAPPR_RP_OK);
	zassert_equal(d.kind, REMAPPR_ROUTE_RELAY);
	zassert_equal(d.pipe, pipe);
	zassert_equal(d.request_id, 0x05);
	zassert_equal(d.target_node, 0x0007);

	/* target 0x42 (unknown) -> NO_NODE. */
	make_e2_frame(f, &flen, 0x00, 0x06, 0x0042);
	zassert_equal(remappr_dongle_route_decide(&hub, f, flen, &d), REMAPPR_RP_OK);
	zassert_equal(d.kind, REMAPPR_ROUTE_NO_NODE);

	remappr_pair_dev_reset(&dev.pair);
	remappr_hub_reset(&hub);
}

/* §7.2 dongle self-identification: the COMMON discovery records a host reads to
 * recognize a dongle (proto_max 2, role = DONGLE) and size its transport. These
 * are fixed records — no hub state — so the dongle answers them with an empty
 * roster, which is exactly the "connect to an unpaired dongle" case. */
ZTEST(dongle_hub, test_self_identification)
{
	uint8_t buf[64];

	/* GET_DEVICE_INFO: 16-byte record, proto_max 2, fw echoed, no config. */
	struct remappr_dongle_self self = {.fw_minor = 1};
	int n = remappr_dongle_self_device_info(&self, buf, sizeof(buf));

	zassert_equal(n, 16, "device-info is 16 bytes");
	zassert_equal(buf[0] | (buf[1] << 8), 1, "proto_min 1");
	zassert_equal(buf[2] | (buf[3] << 8), 2, "proto_max 2 (universal-capable)");
	zassert_equal(buf[4] | (buf[5] << 8), 0, "no config schema");
	zassert_equal(buf[6], 0, "fw_major echoed");
	zassert_equal(buf[7], 1, "fw_minor echoed");
	zassert_equal(buf[8], 0, "fw_patch echoed");
	zassert_equal(buf[11], 0, "no active config");
	zassert_equal((uint32_t)(buf[12] | (buf[13] << 8) | (buf[14] << 16) |
				 (buf[15] << 24)),
		      0U, "config_version 0");

	/* GET_PERSONALITY_MAP: role = DONGLE is the byte the app branches on. */
	n = remappr_dongle_self_personality(&self, buf, sizeof(buf));
	zassert_equal(n, 4 + 2 * 3 + 4 + 4 + 9, "hdr + 2 ns records + hw_caps + function_bits + cluster_id + uid_len 0");
	zassert_equal(buf[0], REMAPPR_ROLE_DONGLE, "role = DONGLE");
	zassert_equal(buf[1], REMAPPR_PERSONALITY_DONGLE, "personality = DONGLE");
	zassert_equal(buf[2], 2, "proto_major 2");
	zassert_equal(buf[3], 2, "ns_count: COMMON + DONGLE");
	zassert_equal(buf[4], 0x00, "first ns = COMMON");
	zassert_equal(buf[5] | (buf[6] << 8),
		      (1 << 0x01) | (1 << 0x04) | (1 << 0x06) | (1 << 0x0A),
		      "COMMON mask: device-info/personality/limits/fw-info");
	zassert_equal(buf[7], 0x07, "second ns = DONGLE");
	zassert_equal(buf[8] | (buf[9] << 8),
		      (1 << 0x01) | (1 << 0x02) | (1 << 0x03) | (1 << 0x04) |
			      (1 << 0x05) | (1 << 0x06) | (1 << 0x07) | (1 << 0x08) |
			      (1 << 0x09) | (1 << 0x0B),
		      "DONGLE mask: every served verb 0x01..0x09 + 0x0B");
	zassert_equal((uint32_t)(buf[10] | (buf[11] << 8) | (buf[12] << 16) |
				 (buf[13] << 24)),
		      0U, "hw_caps 0");

	/* The dongle's hardware rides the same u32 (input-layout plan §1). */
	self.hw_caps = 0x01000207U;
	zassert_equal(remappr_dongle_self_personality(&self, buf, sizeof(buf)),
		      4 + 2 * 3 + 4 + 4 + 9);
	zassert_equal((uint32_t)(buf[10] | (buf[11] << 8) | (buf[12] << 16) |
				 ((uint32_t)buf[13] << 24)),
		      0x01000207U, "hw_caps echoed");
	self.hw_caps = 0U;

	/* The function_bits tail follows hw_caps (universal device model §3.4). */
	self.function_bits = 0x1FU;
	zassert_equal(remappr_dongle_self_personality(&self, buf, sizeof(buf)),
		      4 + 2 * 3 + 4 + 4 + 9);
	zassert_equal((uint32_t)(buf[14] | (buf[15] << 8) | (buf[16] << 16) |
				 ((uint32_t)buf[17] << 24)),
		      0x1FU, "function_bits after hw_caps");
	self.function_bits = 0U;

	/* cluster_id (always 0: a dongle is in no cluster) and the chip UID. */
	self.uid_len = REMAPPR_NODE_UID_LEN;
	for (uint8_t i = 0; i < REMAPPR_NODE_UID_LEN; i++) {
		self.uid[i] = (uint8_t)(0xA0 + i);
	}
	zassert_equal(remappr_dongle_self_personality(&self, buf, sizeof(buf)),
		      4 + 2 * 3 + 4 + 4 + 9 + REMAPPR_NODE_UID_LEN);
	for (int i = 0; i < 8; i++) {
		zassert_equal(buf[18 + i], 0, "cluster_id 0");
	}
	zassert_equal(buf[26], REMAPPR_NODE_UID_LEN, "uid_len");
	zassert_mem_equal(&buf[27], self.uid, REMAPPR_NODE_UID_LEN, "uid");
	zassert_true(remappr_dongle_self_personality(&self, buf, 34) < 0,
		     "the uid needs its 8 bytes");
	self.uid_len = 0U;

	/* A board that declares a bootloader entry also lists ENTER_BOOTLOADER. */
	self.can_enter_bootloader = true;
	zassert_equal(remappr_dongle_self_personality(&self, buf, sizeof(buf)),
		      4 + 2 * 3 + 4 + 4 + 9);
	zassert_equal(buf[8] | (buf[9] << 8),
		      (1 << 0x01) | (1 << 0x02) | (1 << 0x03) | (1 << 0x04) |
			      (1 << 0x05) | (1 << 0x06) | (1 << 0x07) | (1 << 0x08) |
			      (1 << 0x09) | (1 << 0x0A) | (1 << 0x0B),
		      "DONGLE mask + enter-bootloader 0x0A");
	zassert_equal(buf[5] | (buf[6] << 8),
		      (1 << 0x01) | (1 << 0x04) | (1 << 0x06) | (1 << 0x0A) | (1 << 0x0B),
		      "COMMON mask + ENTER_BOOTLOADER 0x0B");
	self.can_enter_bootloader = false;

	/* GET_LIMITS: transport figures; no config store. */
	/* The app passes its inbound-queue depth (REMAPPR_CONTROL_MAX_OUTSTANDING,
	 * 4): advertised verbatim, never more than the queue holds. */
	n = remappr_dongle_self_limits(&self, 4U, buf, sizeof(buf));
	zassert_equal(n, 16, "limits is 16 bytes");
	zassert_equal(buf[0] | (buf[1] << 8), 48, "max_unsealed_chunk");
	zassert_equal(buf[2] | (buf[3] << 8), 16, "max_sealed_chunk");
	zassert_equal(buf[4] | (buf[5] << 8), 64, "transport_frame_cap");
	zassert_equal(buf[6] | (buf[7] << 8), 16, "blob_align");
	zassert_equal(buf[8] | (buf[9] << 8), 0, "no config store");
	zassert_equal(buf[10], 4, "max_outstanding = the inbound queue depth");
	zassert_equal(buf[11], 1, "supports_fragmentation");
	zassert_equal(buf[12] | (buf[13] << 8) | (buf[14] << 16) | (buf[15] << 24),
		      0, "dongle advertises no keyboard behavior features (§7.4)");

	/* ... and capped at what the relay pending table can track. */
	zassert_equal(remappr_dongle_self_limits(&self, 200U, buf, sizeof(buf)), 16);
	zassert_equal(buf[10], REMAPPR_HUB_PENDING_MAX, "capped at the pending table");

	/* Short buffers are rejected (ENOSPC), never a partial record. */
	zassert_true(remappr_dongle_self_device_info(&self, buf, 15) < 0,
		     "device-info needs 16");
	zassert_true(remappr_dongle_self_personality(&self, buf, 26) < 0,
		     "personality needs 27");
	zassert_true(remappr_dongle_self_limits(&self, 4U, buf, 15) < 0,
		     "limits needs 16");

	/* With a config store: schema, active version and capacity are reported. */
	self = (struct remappr_dongle_self){
		.schema_version = 1,
		.has_active = true,
		.config_version = 0x01020304U,
		.max_config_bytes = 1024,
	};
	zassert_equal(remappr_dongle_self_device_info(&self, buf, sizeof(buf)), 16);
	zassert_equal(buf[4] | (buf[5] << 8), 1, "schema version");
	zassert_equal(buf[11], 1, "active config");
	zassert_equal((uint32_t)(buf[12] | (buf[13] << 8) | (buf[14] << 16) |
				 ((uint32_t)buf[15] << 24)),
		      0x01020304U, "config_version");
	zassert_equal(remappr_dongle_self_limits(&self, 4U, buf, sizeof(buf)), 16);
	zassert_equal(buf[8] | (buf[9] << 8), 1024, "max_config_bytes");
}

/* ==========================================================================
 * §6.4 relay control-session ownership (defense-in-depth owner guard)
 * ========================================================================== */

/* The relay's universal-frame handshake peek: AUTH_BEGIN/FINISH only, sealed
 * forms (inner 0xE1) and short/garbled frames excluded. */
ZTEST(dongle_hub, test_relay_frame_is_handshake)
{
	uint8_t f[13];
	size_t flen;

	make_e2_frame(f, &flen, 0x00, 0x11, 0x0007);
	f[9] = REMAPPR_HUB_CMD_AUTH_BEGIN;
	zassert_true(remappr_hub_frame_is_handshake(f, flen), "BEGIN is a handshake");
	f[9] = REMAPPR_HUB_CMD_AUTH_FINISH;
	zassert_true(remappr_hub_frame_is_handshake(f, flen), "FINISH is a handshake");

	f[9] = 0x01; /* a normal verb */
	zassert_false(remappr_hub_frame_is_handshake(f, flen), "non-handshake verb");
	f[9] = 0xE1; /* sealed relay inner tag */
	zassert_false(remappr_hub_frame_is_handshake(f, flen), "sealed is not a handshake");

	f[9] = REMAPPR_HUB_CMD_AUTH_BEGIN;
	f[1] = 0x09; /* wrong UCH version */
	zassert_false(remappr_hub_frame_is_handshake(f, flen), "wrong UCH version");
	f[1] = REMAPPR_HUB_UCH_VERSION;
	f[0] = 0x00; /* not the universal tag */
	zassert_false(remappr_hub_frame_is_handshake(f, flen), "not 0xE2");
	f[0] = REMAPPR_HUB_UNIVERSAL_TAG;
	zassert_false(remappr_hub_frame_is_handshake(f, 9), "too short to hold inner");
	zassert_false(remappr_hub_frame_is_handshake(NULL, 13), "NULL");
}

/* Concurrent handshakes to DIFFERENT nodes never block each other (per-pipe). */
ZTEST(dongle_hub, test_relay_owner_concurrent_different_nodes)
{
	struct remappr_hub hub;
	const uint8_t a = REMAPPR_RADIO_PIPE_FIRST;       /* node A */
	const uint8_t b = REMAPPR_RADIO_PIPE_FIRST + 1U;  /* node B */

	hub_init(&hub);

	/* USB owns node A. */
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, a, REMAPPR_ORIGIN_USB,
							 true, 1000U));
	remappr_hub_relay_owner_after(&hub, a, REMAPPR_ORIGIN_USB, true, 1000U);

	/* A handshake (even from another origin) to node B is independent. */
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, b, REMAPPR_ORIGIN_BLE,
							 true, 1000U),
		      "different node must not be blocked");
	remappr_hub_relay_owner_after(&hub, b, REMAPPR_ORIGIN_BLE, true, 1000U);

	/* Each node keeps its own owner; neither dislodges the other. */
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, a, REMAPPR_ORIGIN_USB,
							 true, 1100U));
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, b, REMAPPR_ORIGIN_BLE,
							 true, 1100U));
	remappr_hub_reset(&hub);
}

/* A second origin must NOT barge into a live session to the SAME node; the owner
 * re-handshakes freely; a non-handshake is never blocked here. */
ZTEST(dongle_hub, test_relay_owner_second_origin_same_node_blocked)
{
	struct remappr_hub hub;
	const uint8_t a = REMAPPR_RADIO_PIPE_FIRST;

	hub_init(&hub);
	remappr_hub_relay_owner_after(&hub, a, REMAPPR_ORIGIN_USB, true, 1000U);

	zassert_true(remappr_hub_relay_handshake_blocks(&hub, a, REMAPPR_ORIGIN_BLE,
							true, 1100U),
		     "second origin's handshake must be blocked");
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, a, REMAPPR_ORIGIN_USB,
							 true, 1100U),
		      "owner may re-handshake (rekey)");
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, a, REMAPPR_ORIGIN_BLE,
							 false, 1100U),
		      "a non-handshake frame is never blocked by the owner guard");
	remappr_hub_reset(&hub);
}

/* An idle lease expires (TTL), after which a different origin may claim. */
ZTEST(dongle_hub, test_relay_owner_lease_expires)
{
	struct remappr_hub hub;
	const uint8_t a = REMAPPR_RADIO_PIPE_FIRST;

	hub_init(&hub);
	remappr_hub_relay_owner_after(&hub, a, REMAPPR_ORIGIN_USB, true, 1000U);

	zassert_true(remappr_hub_relay_handshake_blocks(
			     &hub, a, REMAPPR_ORIGIN_BLE, true,
			     1000U + REMAPPR_HUB_CTRL_OWNER_TTL_MS - 1U),
		     "lease still live just before TTL");
	zassert_false(remappr_hub_relay_handshake_blocks(
			      &hub, a, REMAPPR_ORIGIN_BLE, true,
			      1000U + REMAPPR_HUB_CTRL_OWNER_TTL_MS),
		      "lease expired at TTL -> a new origin may claim");
	remappr_hub_reset(&hub);
}

/* The owner's own NON-handshake (sealed-verb) traffic refreshes the lease, so a
 * long-running session never lapses mid-flight and a second origin cannot barge
 * in across the gap (§I MEDIUM: refresh on every sealed verb from the owner, not
 * just on the handshake that opened the session). */
ZTEST(dongle_hub, test_relay_owner_sealed_verb_refreshes_lease)
{
	struct remappr_hub hub;
	const uint8_t a = REMAPPR_RADIO_PIPE_FIRST;
	const uint32_t t0 = 1000U;
	const uint32_t ttl = REMAPPR_HUB_CTRL_OWNER_TTL_MS;

	hub_init(&hub);
	remappr_hub_relay_owner_after(&hub, a, REMAPPR_ORIGIN_USB, true, t0);

	/* Just before the original deadline the owner forwards a sealed verb (NOT a
	 * handshake); it must extend the lease a full TTL from that moment. */
	remappr_hub_relay_owner_after(&hub, a, REMAPPR_ORIGIN_USB, false,
				      t0 + ttl - 1U);

	/* Past the ORIGINAL deadline, where the lease would have lapsed without the
	 * refresh, a second origin is still blocked. */
	zassert_true(remappr_hub_relay_handshake_blocks(&hub, a, REMAPPR_ORIGIN_BLE,
							true, t0 + ttl + 1U),
		     "owner's sealed verb must refresh the lease past the old TTL");

	/* It still expires a full TTL after the LAST owner frame, not forever. */
	zassert_true(remappr_hub_relay_handshake_blocks(
			     &hub, a, REMAPPR_ORIGIN_BLE, true,
			     (t0 + ttl - 1U) + ttl - 1U),
		     "refreshed lease live just before the new TTL");
	zassert_false(remappr_hub_relay_handshake_blocks(
			      &hub, a, REMAPPR_ORIGIN_BLE, true,
			      (t0 + ttl - 1U) + ttl),
		      "refreshed lease expires a full TTL after the last owner verb");
	remappr_hub_reset(&hub);
}

/* Tearing the pipe down (unbond) releases its relay owner. */
ZTEST(dongle_hub, test_relay_owner_released_on_unbond)
{
	struct remappr_hub hub;
	struct sim_dev dev;

	hub_init(&hub);
	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	remappr_hub_relay_owner_after(&hub, pipe, REMAPPR_ORIGIN_USB, true, 1000U);
	zassert_true(remappr_hub_relay_handshake_blocks(&hub, pipe, REMAPPR_ORIGIN_BLE,
							true, 1100U));

	zassert_equal(remappr_hub_unbond(&hub, pipe), REMAPPR_RP_OK);
	zassert_false(remappr_hub_relay_handshake_blocks(&hub, pipe, REMAPPR_ORIGIN_BLE,
							 true, 1100U),
		      "unbond must release the relay owner");

	remappr_pair_dev_reset(&dev.pair);
	remappr_hub_reset(&hub);
}

/* Send one PAIR_REQ through pipe 0 of an already-open window and return the
 * pipe the hub assigned in its PAIR_RSP. @p req_len trims the REQ to an older
 * wire version (REMAPPR_PAIR_REQ_LEN_V2 = v2, no node_role). */
static uint8_t send_req_get_rsp_pipe(struct remappr_hub *hub, struct sim_dev *dev,
				     const uint8_t *device_id, size_t req_len)
{
	uint8_t payload[REMAPPR_RADIO_PAIR_MAX];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_hub_out out;
	struct remappr_radio_view v;

	memset(dev, 0, sizeof(*dev));

	int n = remappr_pair_dev_start(&dev->pair, REMAPPR_RADIO_DEV_KEYBOARD, 1, 1,
				       device_id, 0U, payload, sizeof(payload));

	zassert_equal(n, REMAPPR_PAIR_REQ_LEN);

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, payload, req_len,
				      pkt, sizeof(pkt), NULL);

	zassert_equal(remappr_hub_rx(hub, REMAPPR_RADIO_PIPE_PAIRING, pkt,
				     (size_t)len, 0U, 0U, &out),
		      REMAPPR_HUB_ACT_TX);
	zassert_equal(remappr_radio_parse(out.tx, out.tx_len, &v), REMAPPR_RP_OK);
	zassert_equal(out.tx[v.payload_off], REMAPPR_PAIR_OP_RSP);
	return out.tx[v.payload_off + 3U]; /* PAIR_RSP pipe byte */
}

/* A re-pair REQ points pair_pipe at the node's own bonded pipe. If that exchange
 * is abandoned, the NEXT (different) device pairing in the same window must get
 * the window's reserved free pipe — not the re-pairing node's pipe, which would
 * evict that node's bond on CONFIRM. */
ZTEST(dongle_hub, test_aborted_repair_does_not_redirect_next_pairing)
{
	static struct remappr_hub hub;
	static struct sim_dev x, x_retry, y;
	static const uint8_t id_x[REMAPPR_PAIR_DEVICE_ID_LEN] = {
		0x51, 0x52, 0x53, 0x54, 0x55, 0x56,
	};

	hub_init(&hub);

	uint8_t px = pair_device_full(&hub, &x, REMAPPR_RADIO_DEV_KEYBOARD, id_x,
				      0U, NULL);
	int reserved = remappr_hub_pair_window(&hub, true);

	zassert_true(reserved > 0 && reserved != (int)px);

	/* X re-pairs (lands on its own pipe) but never confirms. */
	zassert_equal(send_req_get_rsp_pipe(&hub, &x_retry, id_x,
					    REMAPPR_PAIR_REQ_LEN),
		      px);

	/* Fresh device Y in the same window gets the reserved free pipe. */
	zassert_equal(send_req_get_rsp_pipe(&hub, &y, NULL, REMAPPR_PAIR_REQ_LEN),
		      (uint8_t)reserved,
		      "a non-matching REQ must not inherit the redirected pipe");
	zassert_true(hub.pipe[px].bonded, "X's bond untouched");

	remappr_pair_dev_reset(&x.pair);
	remappr_pair_dev_reset(&x_retry.pair);
	remappr_pair_dev_reset(&y.pair);
	remappr_hub_reset(&hub);
}

/* The v2 (44-byte) PAIR_REQ carries the device_id at the same offset as v3, so
 * a v2 node re-pairing must reuse its pipe too instead of leaking a fresh one. */
ZTEST(dongle_hub, test_v2_req_reuses_pipe_by_device_id)
{
	static struct remappr_hub hub;
	static struct sim_dev dev, retry;
	static const uint8_t id_a[REMAPPR_PAIR_DEVICE_ID_LEN] = {
		0x61, 0x62, 0x63, 0x64, 0x65, 0x66,
	};

	hub_init(&hub);

	uint8_t first = pair_device_full(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD,
					 id_a, 0U, NULL);

	zassert_true(remappr_hub_pair_window(&hub, true) > 0);
	zassert_equal(send_req_get_rsp_pipe(&hub, &retry, id_a,
					    REMAPPR_PAIR_REQ_LEN_V2),
		      first, "v2 re-pair reuses the node's existing pipe");

	remappr_pair_dev_reset(&dev.pair);
	remappr_pair_dev_reset(&retry.pair);
	remappr_hub_reset(&hub);
}

/* Forgetting a node that still holds a key and a media usage must release both
 * on the host: unbond clears the pipe's failsafe, so the hub owes the releases
 * and the next tick emits them. */
ZTEST(dongle_hub, test_unbond_releases_held_usages)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t cp[REMAPPR_RADIO_CONSUMER_PAYLOAD] = {0xE9, 0x00};
	uint8_t sp[REMAPPR_RADIO_SYSTEM_PAYLOAD] = {0x82};

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &dev, pipe);
	nkro_with(nkro, 2, 0x04);
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
				 nkro, sizeof(nkro), 0U, 1000U, &out),
		      REMAPPR_HUB_ACT_KBD_REPORT);
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_CONSUMER, cp,
				 sizeof(cp), 1U, 1100U, &out),
		      REMAPPR_HUB_ACT_CONSUMER);
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_SYSTEM, sp,
				 sizeof(sp), 2U, 1200U, &out),
		      REMAPPR_HUB_ACT_SYSTEM);

	zassert_equal(remappr_hub_unbond(&hub, pipe), REMAPPR_RP_OK);

	int act = remappr_hub_tick(&hub, 1300U, &out);
	uint8_t zeros[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	zassert_equal(act, REMAPPR_HUB_ACT_KBD_REPORT | REMAPPR_HUB_ACT_CONSUMER |
				   REMAPPR_HUB_ACT_SYSTEM);
	zassert_mem_equal(out.kbd, zeros, sizeof(zeros));
	zassert_equal(out.consumer, 0U);
	zassert_equal(out.system, 0U);

	/* Owed once, not forever. */
	zassert_equal(remappr_hub_tick(&hub, 1400U, &out), 0);

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

/* A mouse that goes silent with a button down must not leave it held on the
 * host: the failsafe releases it, and only when one is held. */
ZTEST(dongle_hub, test_failsafe_releases_mouse_buttons)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	uint8_t mp[REMAPPR_RADIO_MOUSE_PAYLOAD];
	struct remappr_radio_mouse m = {.buttons = 0x01, .dx = 3};

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_MOUSE);

	resume_session(&hub, &dev, pipe);
	zassert_equal(remappr_radio_mouse_encode(&m, mp), REMAPPR_RP_OK);
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_MOUSE, mp,
				 sizeof(mp), 0U, 1000U, &out),
		      REMAPPR_HUB_ACT_MOUSE_REPORT);

	int act = remappr_hub_tick(&hub, 1000U + 100000U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_MOUSE_REPORT, "release on expiry");
	zassert_equal(out.mouse.buttons, 0U);
	zassert_equal(out.mouse.dx, 0, "a release carries no motion");

	/* Buttons up before going silent: nothing to release. */
	m.buttons = 0U;
	zassert_equal(remappr_radio_mouse_encode(&m, mp), REMAPPR_RP_OK);
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_MOUSE, mp,
				 sizeof(mp), 1U, 200000U, &out),
		      REMAPPR_HUB_ACT_MOUSE_REPORT);
	zassert_equal(remappr_hub_tick(&hub, 200000U + 100000U, &out), 0);

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

/* Forgetting a mouse that holds a button owes the release to the next tick. */
ZTEST(dongle_hub, test_unbond_releases_mouse_buttons)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	uint8_t mp[REMAPPR_RADIO_MOUSE_PAYLOAD];
	const struct remappr_radio_mouse m = {.buttons = 0x02};

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_MOUSE);

	resume_session(&hub, &dev, pipe);
	zassert_equal(remappr_radio_mouse_encode(&m, mp), REMAPPR_RP_OK);
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_MOUSE, mp,
				 sizeof(mp), 0U, 1000U, &out),
		      REMAPPR_HUB_ACT_MOUSE_REPORT);
	zassert_equal(remappr_hub_unbond(&hub, pipe), REMAPPR_RP_OK);

	zassert_equal(remappr_hub_tick(&hub, 1100U, &out),
		      REMAPPR_HUB_ACT_MOUSE_REPORT);
	zassert_equal(out.mouse.buttons, 0U);
	zassert_equal(remappr_hub_tick(&hub, 1200U, &out), 0, "owed once");

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

/* The beacon ACK bit says the session took a frame. Input on a bonded pipe
 * whose session is gone (the dongle restarted, or dropped it on the abuse
 * limit) still reaches the radio but leaves the bit clear, which is what tells
 * the node to resume. */
ZTEST(dongle_hub, test_ack_bit_needs_a_session)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	struct remappr_radio_beacon b;
	uint8_t buf[REMAPPR_RADIO_BEACON_WIRE_MAX];
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &dev, pipe);
	for (uint32_t i = 0U; i < REMAPPR_RADIO_ACK_HOLD_PERIODS; i++) {
		(void)remappr_hub_beacon(&hub, 4000U, buf, sizeof(buf)); /* drain */
	}

	nkro_with(nkro, 2, 0x04);
	zassert_true(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
				nkro, sizeof(nkro), 0U, 5000U, &out) >= 0);
	int len = remappr_hub_beacon(&hub, 8000U, buf, sizeof(buf));

	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.ack_bitmap, (uint8_t)(1U << pipe), "session took it");

	/* What the §17 abuse limit leaves: the bond, no session. Once the hold of
	 * the last accepted frame runs out, rejected frames do not renew it. */
	remappr_session_reset(&hub.pipe[pipe].session);
	hub.pipe[pipe].session_up = false;
	for (uint32_t i = 1U; i < REMAPPR_RADIO_ACK_HOLD_PERIODS; i++) {
		(void)remappr_hub_beacon(&hub, 8000U, buf, sizeof(buf));
	}

	nkro_with(nkro, 2, 0x05);
	zassert_true(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_KBD_STATE,
				nkro, sizeof(nkro), 1U, 9000U, &out) < 0);
	len = remappr_hub_beacon(&hub, 12000U, buf, sizeof(buf));
	(void)remappr_radio_beacon_decode(buf, (size_t)len, &b);
	zassert_equal(b.ack_bitmap, 0U, "no session, no ACK bit");

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

/* Footprint guard for the per-pipe table (8 entries): field order is packed.
 * 128: + the session's salt_dgl (8 B per pipe). 136: + KBD_EXT (6 B) and the
 * per-pipe mouse buttons (1 B). */
ZTEST(dongle_hub, test_pipe_struct_is_packed)
{
	zassert_true(sizeof(struct remappr_hub_pipe) <= 136U,
		     "struct remappr_hub_pipe grew to %u B",
		     (unsigned int)sizeof(struct remappr_hub_pipe));
}

/* A joystick's gamepad report (input-layout plan §7) reaches the gamepad
 * interface byte for byte; a joystick that goes silent off-centre is put back
 * to neutral, and one already neutral is left alone. */
ZTEST(dongle_hub, test_gamepad_routing_and_failsafe)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	static const uint8_t neutral[] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;
	uint8_t gp[REMAPPR_RADIO_GAMEPAD_PAYLOAD] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_JOYSTICK);

	resume_session(&hub, &dev, pipe);
	gp[0] = 0x01;              /* button 1 */
	gp[4] = 2U;                /* hat right */
	gp[5] = 0x01;              /* X = -32767 (0x8001 LE) */
	gp[6] = 0x80;
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_GAMEPAD,
				 gp, sizeof(gp), 0U, 1000U, &out),
		      REMAPPR_HUB_ACT_GAMEPAD);
	zassert_mem_equal(out.gamepad, gp, sizeof(gp));

	int act = remappr_hub_tick(&hub, 1000U + 100000U, &out);

	zassert_equal(act, REMAPPR_HUB_ACT_GAMEPAD, "neutral on expiry");
	zassert_mem_equal(out.gamepad, neutral, sizeof(neutral));

	/* Back at neutral before going silent: nothing to put back. */
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_GAMEPAD,
				 neutral, sizeof(neutral), 1U, 200000U, &out),
		      REMAPPR_HUB_ACT_GAMEPAD);
	zassert_equal(remappr_hub_tick(&hub, 200000U + 100000U, &out), 0);

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

/* Forgetting a joystick held off-centre owes a neutral report to the next
 * tick, once. */
ZTEST(dongle_hub, test_unbond_neutralises_gamepad)
{
	static struct remappr_hub hub;
	static struct sim_dev dev;
	struct remappr_hub_out out;
	static const uint8_t neutral[] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;
	uint8_t gp[REMAPPR_RADIO_GAMEPAD_PAYLOAD] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	hub_init(&hub);

	uint8_t pipe = pair_device(&hub, &dev, REMAPPR_RADIO_DEV_JOYSTICK);

	resume_session(&hub, &dev, pipe);
	gp[7] = 0xE8; /* Y = 1000 (0x03E8 LE) */
	gp[8] = 0x03;
	zassert_equal(send_input(&hub, &dev, pipe, REMAPPR_RADIO_REPORT_GAMEPAD,
				 gp, sizeof(gp), 0U, 1000U, &out),
		      REMAPPR_HUB_ACT_GAMEPAD);

	zassert_equal(remappr_hub_unbond(&hub, pipe), REMAPPR_RP_OK);
	zassert_equal(remappr_hub_tick(&hub, 1100U, &out), REMAPPR_HUB_ACT_GAMEPAD);
	zassert_mem_equal(out.gamepad, neutral, sizeof(neutral));
	zassert_equal(remappr_hub_tick(&hub, 1200U, &out), 0, "owed once");

	remappr_session_reset(&dev.session);
	remappr_hub_reset(&hub);
}

/* Audit 2026-11 #60: two pointers share the host pointer. One releasing must not
 * drop a button the other holds, and only the pipe holding a media usage may
 * release it. */
ZTEST(dongle_hub, test_two_pipes_mouse_and_media_merge)
{
	static struct remappr_hub hub;
	static struct sim_dev a, b;
	struct remappr_hub_out out;
	uint8_t mp[REMAPPR_RADIO_MOUSE_PAYLOAD];
	struct remappr_radio_mouse m = {0};

	hub_init(&hub);

	uint8_t pa = pair_device(&hub, &a, REMAPPR_RADIO_DEV_MOUSE);
	uint8_t pb = pair_device(&hub, &b, REMAPPR_RADIO_DEV_KEYBOARD);

	resume_session(&hub, &a, pa);
	resume_session(&hub, &b, pb);

	m.buttons = 0x01U; /* A holds left */
	zassert_equal(remappr_radio_mouse_encode(&m, mp), REMAPPR_RP_OK);
	(void)send_input(&hub, &a, pa, REMAPPR_RADIO_REPORT_MOUSE, mp, sizeof(mp), 0U,
			 1000U, &out);
	m.buttons = 0x00U; /* B moves with nothing held */
	m.dx = 3;
	zassert_equal(remappr_radio_mouse_encode(&m, mp), REMAPPR_RP_OK);
	zassert_equal(send_input(&hub, &b, pb, REMAPPR_RADIO_REPORT_MOUSE, mp, sizeof(mp),
				 1U, 2000U, &out),
		      REMAPPR_HUB_ACT_MOUSE_REPORT);
	zassert_equal(out.mouse.buttons, 0x01U, "A's held button survives B's report");
	zassert_equal(out.mouse.dx, 3);

	uint8_t cp[REMAPPR_RADIO_CONSUMER_PAYLOAD] = {0xE9, 0x00};

	(void)send_input(&hub, &a, pa, REMAPPR_RADIO_REPORT_CONSUMER, cp, sizeof(cp), 2U,
			 3000U, &out);
	cp[0] = 0x00U;
	zassert_equal(send_input(&hub, &b, pb, REMAPPR_RADIO_REPORT_CONSUMER, cp,
				 sizeof(cp), 3U, 4000U, &out),
		      0, "a release from a pipe not holding the usage is ignored");
	zassert_equal(send_input(&hub, &a, pa, REMAPPR_RADIO_REPORT_CONSUMER, cp,
				 sizeof(cp), 4U, 5000U, &out),
		      REMAPPR_HUB_ACT_CONSUMER);
	zassert_equal(out.consumer, 0U);

	remappr_session_reset(&a.session);
	remappr_session_reset(&b.session);
	remappr_hub_reset(&hub);
}
