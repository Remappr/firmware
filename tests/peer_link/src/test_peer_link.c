// Pattern check: no GoF pattern (-) — rejected — ztest cases with a fake hub rig on the mock radio, no design surface
/*
 * ESB peer ACK-payload link core (docs/plans/universal-device-model.md §8.4, D6 part
 * 8b): the follower (lib/peer_link) against a fake hub, the real lib/dongle_hub
 * plus the lib/peer_link ACK queue, over the mock PHY's ESB model (packet ids,
 * retransmits, ACK payloads delivered on the next new frame, loss injection).
 * One process plays both ends on one shared clock; the hub's clock runs
 * HUB_SKEW ahead.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/dongle_hub.h>
#include <remappr/peer_link.h>
#include <remappr/radio_phy.h>

void phy_mock_reset(void);
void phy_mock_lose_frames(uint8_t n);
void phy_mock_lose_acks(uint8_t n);

#define HUB_SKEW 5000U
#define AIR_US   120U
#define LOG_MAX  32

static const uint8_t seed[] = {10, 20, 30};
/* The hub's hop map is unused on the peer link but init still wants one. */
static const uint8_t allowed[] = {2, 8, 14, 20, 26, 32, 38, 44, 50, 56, 62, 68};

static const struct remappr_hub_config hub_cfg = {
	.proto_min = 1,
	.proto_max = 1,
	/* Sums to 925: the bond starts on seed[925 % 3] = 20, not the pairing channel. */
	.addr_base = {0xE7, 0xE7, 0xE7, 0xE8},
	.addr_prefix = {0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
};

static struct rig {
	struct remappr_hub hub;
	struct remappr_plink_hub hq;
	struct remappr_plink link;
	uint32_t now;

	uint8_t ack[REMAPPR_RADIO_PKT_MAX];
	uint8_t ack_len;
	uint32_t tx_frames;      /* follower tx() calls */

	/* hub side */
	struct remappr_hub_bond hub_bond;
	bool hub_bonded;
	uint8_t kbd_log[LOG_MAX][REMAPPR_RADIO_KBD_PAYLOAD];
	uint16_t age_log[LOG_MAX];
	uint32_t kbd_reports;
	uint32_t mouse_reports;
	int32_t mouse_dx;
	uint8_t mouse_buttons_log[LOG_MAX];
	uint8_t hub_ctrl[REMAPPR_RADIO_CTRL_MAX];
	uint8_t hub_ctrl_len;
	uint32_t hub_ctrls;

	/* follower side */
	struct remappr_link_bond bond;
	bool bond_stored;
	bool bond_cleared;
	uint8_t ctrl_log[LOG_MAX][REMAPPR_RADIO_CTRL_MAX];
	uint8_t ctrl_len_log[LOG_MAX];
	uint32_t ctrls;
	uint32_t times;
	uint32_t time_hub;
	uint32_t time_local;
	bool entered_session;    /* the follower went through SESSION */
} R;

/* ---- fake hub ------------------------------------------------------------------ */

static void hub_pump(void)
{
	struct remappr_plink_hub_out ho;

	for (int i = 0; i < 4; i++) {
		enum remappr_plink_hub_verdict v = remappr_plink_hub_next(&R.hq, R.now, &ho);

		if (v == REMAPPR_PLINK_HUB_ARM) {
			if (remappr_phy_hub.ack_put(ho.pipe, ho.buf, ho.len) == 0) {
				remappr_plink_hub_armed(&R.hq, &ho, R.now);
			}
			return;
		}
		if (v != REMAPPR_PLINK_HUB_DROP) {
			return;
		}
		zassert_ok(remappr_phy_hub.ack_drop());
		remappr_plink_hub_dropped(&R.hq);
	}
}

static void hub_take(int a, const struct remappr_hub_out *o, uint8_t pipe)
{
	if ((a & REMAPPR_HUB_ACT_TX) != 0) {
		zassert_ok(remappr_plink_hub_push(&R.hq, o->tx_pipe, o->tx, o->tx_len));
	}
	if ((a & REMAPPR_HUB_ACT_BOND_STORE) != 0) {
		R.hub_bond = *o->bond;
		R.hub_bonded = true;
	}
	if ((a & REMAPPR_HUB_ACT_POLL) != 0) {
		remappr_plink_hub_echo(&R.hq, pipe, o->poll_us, R.now + HUB_SKEW);
	}
	if ((a & REMAPPR_HUB_ACT_KBD_REPORT) != 0 && R.kbd_reports < LOG_MAX) {
		memcpy(R.kbd_log[R.kbd_reports], o->kbd, REMAPPR_RADIO_KBD_PAYLOAD);
		R.age_log[R.kbd_reports] = o->age_us;
	}
	R.kbd_reports += ((a & REMAPPR_HUB_ACT_KBD_REPORT) != 0) ? 1U : 0U;
	if ((a & REMAPPR_HUB_ACT_MOUSE_REPORT) != 0) {
		R.mouse_dx += o->mouse.dx;
		R.mouse_buttons_log[R.mouse_reports % LOG_MAX] = o->mouse.buttons;
		R.mouse_reports++;
	}
	if ((a & REMAPPR_HUB_ACT_CTRL_RX) != 0) {
		memcpy(R.hub_ctrl, o->ctrl, o->ctrl_len);
		R.hub_ctrl_len = o->ctrl_len;
		R.hub_ctrls++;
	}
}

static void on_hub_rx(uint8_t pipe, const uint8_t *d, uint8_t l, int8_t rssi)
{
	struct remappr_hub_out o;
	int a = remappr_hub_rx(&R.hub, pipe, d, l, R.now / 1000U, R.now, &o);

	ARG_UNUSED(rssi);
	remappr_plink_hub_heard(&R.hq, &R.hub, pipe, R.now);
	if (a > 0) {
		hub_take(a, &o, pipe);
	}
	hub_pump();
}

static void on_delivered(uint8_t pipe)
{
	remappr_plink_hub_delivered(&R.hq, pipe);
}

static void hub_up(const struct remappr_hub_bond *bond, uint8_t channel)
{
	static const uint8_t base[4] = {0xE7, 0xE7, 0xE7, 0xE8};

	remappr_hub_reset(&R.hub);
	memset(&R.hub, 0, sizeof(R.hub));
	zassert_ok(remappr_hub_init(&R.hub, &hub_cfg, allowed, ARRAY_SIZE(allowed), 8U, bond,
				    (bond != NULL) ? 1U : 0U));
	remappr_plink_hub_init(&R.hq);
	zassert_ok(remappr_phy_hub.init(base, hub_cfg.addr_prefix, channel, on_hub_rx));
	remappr_phy_hub.set_ack_cb(on_delivered);
}

/* A downlink from the hub: seal it, queue it, arm it if the PHY is free. */
static void hub_send_ctrl(const uint8_t *frame, size_t len)
{
	struct remappr_hub_out o;

	zassert_equal(remappr_hub_tx_control(&R.hub, 1U, frame, len, &o), REMAPPR_HUB_ACT_TX);
	zassert_ok(remappr_plink_hub_push(&R.hq, o.tx_pipe, o.tx, o.tx_len));
	hub_pump();
}

/* ---- follower glue --------------------------------------------------------------- */

static void on_dev_rx(const uint8_t *d, uint8_t l)
{
	memcpy(R.ack, d, l);
	R.ack_len = l;
}

static void take(int a, const struct remappr_plink_out *o)
{
	zassert_true(a >= 0, "follower error %d", a);
	if ((a & REMAPPR_PLINK_ACT_BOND_STORE) != 0) {
		R.bond = o->bond;
		R.bond_stored = true;
		zassert_ok(remappr_phy_dev.set_bond(&o->bond.link));
	}
	if ((a & REMAPPR_PLINK_ACT_BOND_CLEAR) != 0) {
		R.bond_cleared = true;
	}
	if ((a & REMAPPR_PLINK_ACT_CTRL_RX) != 0 && R.ctrls < LOG_MAX) {
		memcpy(R.ctrl_log[R.ctrls], o->ctrl, o->ctrl_len);
		R.ctrl_len_log[R.ctrls] = o->ctrl_len;
	}
	R.ctrls += ((a & REMAPPR_PLINK_ACT_CTRL_RX) != 0) ? 1U : 0U;
	if ((a & REMAPPR_PLINK_ACT_TIME) != 0) {
		R.times++;
		R.time_hub = o->time_hub_us;
		R.time_local = o->time_local_us;
	}
	if (remappr_plink_state_get(&R.link) == REMAPPR_PLINK_SESSION) {
		R.entered_session = true;
	}
}

static void step(void)
{
	static struct remappr_plink_out o;
	static struct remappr_plink_out o2;
	int a = remappr_plink_service(&R.link, R.now, &o);

	take(a, &o);
	if ((a & REMAPPR_PLINK_ACT_TX) == 0) {
		return;
	}
	R.ack_len = 0U;
	R.tx_frames++;

	struct remappr_plink_txres res = {
		.rc = remappr_phy_dev.tx(o.tx_pipe, o.tx_channel, o.tx, o.tx_len),
		.ack = R.ack,
		.ack_len = R.ack_len,
		.now_us = R.now,
	};

	take(remappr_plink_tx_done(&R.link, &res, &o2), &o2);
}

/* Run @p dur µs: service, then sleep as next_wakeup says (100 µs per frame). */
static void run(uint32_t dur)
{
	uint32_t end = R.now + dur;

	while ((int32_t)(end - R.now) > 0) {
		step();
		uint32_t w = remappr_plink_next_wakeup(&R.link, R.now);

		w = (w == 0U) ? 100U : w;
		w = (w > end - R.now) ? end - R.now : w;
		R.now += w;
	}
}

static void follower_up(const struct remappr_link_bond *bond)
{
	const struct remappr_plink_config cfg = {
		.device_type = REMAPPR_RADIO_DEV_KEYBOARD,
		.device_id = {1, 2, 3, 4, 5, 6},
		.proto_min = 1,
		.proto_max = 1,
		.chan_seed = seed,
		.chan_seed_count = ARRAY_SIZE(seed),
		.air_us = AIR_US,
	};

	remappr_plink_reset(&R.link);
	zassert_ok(remappr_plink_init(&R.link, &cfg, bond));
	zassert_ok(remappr_phy_dev.ptx_init(on_dev_rx));
}

/* Pair, bond and link: the hub stays on the pairing channel, so the follower
 * starts its bond on seed[1] and finds the hub by the sweep. */
static void link_up(void)
{
	remappr_hub_reset(&R.hub);   /* PSA keys of the last test */
	remappr_plink_reset(&R.link);
	memset(&R, 0, sizeof(R));
	phy_mock_reset();
	R.now = 1000U;
	hub_up(NULL, seed[0]);
	zassert_true(remappr_hub_pair_window(&R.hub, true) >= 0);
	follower_up(NULL);
	zassert_ok(remappr_plink_pair_start(&R.link, true));
	run(200000U);
	zassert_true(R.bond_stored && R.hub_bonded, "bonded dev %d hub %d", R.bond_stored,
		     R.hub_bonded);
	zassert_equal(remappr_plink_state_get(&R.link), REMAPPR_PLINK_LINKED);
	zassert_true(R.hub.pipe[1].session_up);
}

static void key(uint8_t usage_bit, uint32_t extra)
{
	uint8_t st[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	st[1] = usage_bit;
	zassert_ok(remappr_plink_input_state(&R.link, REMAPPR_RADIO_REPORT_KBD_STATE, st, R.now));
	if (extra > 0U) {
		run(extra);
	}
}

ZTEST_SUITE(peer_link, NULL, NULL, NULL, NULL, NULL);

ZTEST(peer_link, test_pair_session_link)
{
	link_up();
	zassert_equal(R.bond.link.pipe, 1U);
	zassert_equal(R.link.chans[R.link.chan], seed[0], "found the hub where it stayed");
	zassert_true(R.link.stat_sweeps >= 1U);
}

ZTEST(peer_link, test_key_edges_in_order_with_age)
{
	link_up();
	uint32_t base = R.kbd_reports;

	/* Press and release before the core runs: a tap, both edges kept. */
	key(0x04, 0U);
	R.now += 300U;
	key(0x00, 20000U);
	zassert_equal(R.kbd_reports - base, 2U, "reports %u", R.kbd_reports - base);
	zassert_equal(R.kbd_log[base][1], 0x04);
	zassert_equal(R.kbd_log[base + 1U][1], 0x00);
	zassert_true(R.age_log[base] >= 300U, "the press waited %u", R.age_log[base]);
}

ZTEST(peer_link, test_lost_ack_resends_same_frame)
{
	link_up();
	uint32_t base = R.kbd_reports;

	phy_mock_lose_acks(1U); /* the hub hears the press, its ACK is lost */
	key(0x08, 20000U);
	zassert_equal(R.kbd_reports - base, 1U, "the resend was a retransmit");
	zassert_equal(R.hub.pipe[1].session.mic_fail_count, 0U);
	key(0x00, 20000U);
	zassert_equal(R.kbd_reports - base, 2U);
}

ZTEST(peer_link, test_lost_ack_keeps_downlink)
{
	link_up();
	run(100000U);
	/* Wait for a quiet moment: the hub's slot free, nothing owed. */
	run(R.link.last_poll_us + REMAPPR_PLINK_KEEPALIVE_US_DEFAULT - R.now - 5000U);
	zassert_false(R.hq.armed);

	const uint8_t dl[4] = {0xE3, 1, 2, 3};
	uint32_t base = R.ctrls;

	hub_send_ctrl(dl, sizeof(dl));
	/* The press carries the downlink in its ACK, and that ACK is lost: only
	 * the same bytes again make the hub send it again. */
	phy_mock_lose_frames(0U);
	phy_mock_lose_acks(1U);
	key(0x02, 5000U);
	zassert_equal(R.ctrls - base, 1U, "the downlink survived the lost ACK");
	zassert_mem_equal(R.ctrl_log[base], dl, sizeof(dl));
}

ZTEST(peer_link, test_mouse_sum_and_click)
{
	link_up();
	struct remappr_radio_mouse m = {.dx = 5};

	R.mouse_dx = 0;
	zassert_ok(remappr_plink_input_mouse(&R.link, &m, R.now));
	zassert_ok(remappr_plink_input_mouse(&R.link, &m, R.now));
	m.buttons = 1U;
	m.dx = 0;
	zassert_ok(remappr_plink_input_mouse(&R.link, &m, R.now));
	m.buttons = 0U;
	zassert_ok(remappr_plink_input_mouse(&R.link, &m, R.now));
	uint32_t base = R.mouse_reports;

	run(20000U);
	zassert_equal(R.mouse_reports - base, 3U, "moves summed, click kept");
	zassert_equal(R.mouse_dx, 10);
	zassert_equal(R.mouse_buttons_log[(base + 1U) % LOG_MAX], 1U);
	zassert_equal(R.mouse_buttons_log[(base + 2U) % LOG_MAX], 0U);
}

ZTEST(peer_link, test_ctrl_both_ways)
{
	link_up();
	uint8_t up[REMAPPR_RADIO_CTRL_MAX];
	uint8_t dl[3][REMAPPR_RADIO_CTRL_MAX - 1U];

	memset(up, 0x5A, sizeof(up));
	up[0] = 0xE3;
	zassert_ok(remappr_plink_send_ctrl(&R.link, up, sizeof(up)));
	run(2000U);
	zassert_equal(R.hub_ctrl_len, sizeof(up));
	zassert_mem_equal(R.hub_ctrl, up, sizeof(up));

	/* Three downlinks of the most a container holds: the first waits for a
	 * follower frame (a keepalive POLL at the latest), MORE fetches the rest
	 * at once. */
	uint32_t start = R.now;
	uint32_t first = 0U;

	for (int i = 0; i < 3; i++) {
		memset(dl[i], 0x10 + i, sizeof(dl[i]));
		dl[i][0] = 0xE3;
		hub_send_ctrl(dl[i], sizeof(dl[i]));
	}
	while (R.ctrls < 3U && R.now - start < 100000U) {
		run(100U);
		first = (R.ctrls == 1U && first == 0U) ? R.now : first;
	}
	zassert_equal(R.ctrls, 3U);
	zassert_true(first - start <= REMAPPR_PLINK_KEEPALIVE_US_DEFAULT + 1000U, "first %u us",
		     first - start);
	zassert_true(R.now - first < 3000U, "the rest took %u us", R.now - first);
	for (int i = 0; i < 3; i++) {
		zassert_equal(R.ctrl_len_log[i], sizeof(dl[i]));
		zassert_mem_equal(R.ctrl_log[i], dl[i], sizeof(dl[i]));
	}
}

ZTEST(peer_link, test_time_echo)
{
	link_up();
	R.times = 0U;
	run(200000U);
	zassert_true(R.times >= 4U, "samples %u", R.times);
	zassert_equal(R.time_hub - R.time_local, HUB_SKEW - AIR_US);
}

ZTEST(peer_link, test_retried_poll_gives_no_sample)
{
	link_up();
	run(100000U);
	/* Lose the next POLL once: its resend is ACKed and its echo comes, but
	 * no sample may come from it. */
	uint32_t due = R.link.last_poll_us + REMAPPR_PLINK_KEEPALIVE_US_DEFAULT;

	run(due - R.now - 50U);
	uint32_t before = R.times;

	phy_mock_lose_frames(1U);
	run(5000U);
	zassert_false(R.link.echo_wait, "the echo came");
	zassert_equal(R.times, before, "the retried POLL's echo is no sample");
	run(REMAPPR_PLINK_KEEPALIVE_US_DEFAULT);
	zassert_equal(R.times, before + 1U);
}

ZTEST(peer_link, test_idle_link_frees_the_slot)
{
	link_up();
	run(100000U);
	/* Per keepalive: the POLL, the nudge that collects its echo, the nudge
	 * that frees the hub's slot. */
	uint32_t base = R.tx_frames;
	uint32_t times = R.times;

	run(10U * REMAPPR_PLINK_KEEPALIVE_US_DEFAULT);
	zassert_within(R.tx_frames - base, 30U, 2U, "frames %u", R.tx_frames - base);
	zassert_within(R.times - times, 10U, 1U);
	zassert_false(R.hq.armed && R.hq.armed_out.item == REMAPPR_PLINK_HUB_I_ECHO &&
			      !R.link.echo_wait,
		      "an idle hub holds no echo");
}

ZTEST(peer_link, test_lost_hub_sweep_keeps_session)
{
	link_up();
	R.entered_session = false;
	zassert_ok(remappr_phy_hub.ack_listen(seed[2])); /* the hub moved away */
	run(REMAPPR_PLINK_LOSS_US_DEFAULT + 100000U);
	zassert_equal(remappr_plink_state_get(&R.link), REMAPPR_PLINK_LINKED);
	zassert_equal(R.link.chans[R.link.chan], seed[2]);
	zassert_false(R.entered_session, "a short loss keeps the session");

	uint32_t base = R.kbd_reports;

	key(0x10, 20000U);
	zassert_equal(R.kbd_log[R.kbd_reports - 1U][1], 0x10);
	zassert_true(R.kbd_reports > base);
}

ZTEST(peer_link, test_hub_restart_resumes)
{
	link_up();
	struct remappr_hub_bond bond = R.hub_bond;

	/* The hub reboots: it keeps the bond, not the session. */
	hub_up(&bond, seed[0]);
	R.entered_session = false;
	run(200000U);
	zassert_true(R.entered_session, "RESUME sent the follower through SESSION");
	zassert_equal(remappr_plink_state_get(&R.link), REMAPPR_PLINK_LINKED);
	zassert_true(R.hub.pipe[1].session_up);
	uint32_t base = R.kbd_reports;

	key(0x20, 20000U);
	zassert_true(R.kbd_reports > base);
	zassert_equal(R.kbd_log[R.kbd_reports - 1U][1], 0x20);
}

ZTEST(peer_link, test_revoke_unpairs)
{
	link_up();
	struct remappr_hub_out o;

	zassert_true(remappr_hub_pair_window(&R.hub, false) >= 0); /* no re-pair */
	zassert_equal(remappr_hub_revoke(&R.hub, 1U, &o), REMAPPR_HUB_ACT_TX);
	zassert_ok(remappr_plink_hub_push(&R.hq, o.tx_pipe, o.tx, o.tx_len));
	hub_pump();
	run(100000U);
	zassert_true(R.bond_cleared);
	zassert_equal(remappr_plink_state_get(&R.link), REMAPPR_PLINK_UNPAIRED);
}

ZTEST(peer_link, test_slow_sweep)
{
	link_up();
	zassert_ok(remappr_phy_hub.ack_listen(99U)); /* gone for good */
	run(REMAPPR_PLINK_LOSS_US_DEFAULT + REMAPPR_PLINK_FAST_SWEEP_US + 500000U);
	zassert_equal(remappr_plink_state_get(&R.link), REMAPPR_PLINK_SEARCHING);
	uint32_t base = R.tx_frames;

	run(3000000U);
	/* One pass (a frame per channel) a second, give or take a pass. */
	zassert_within(R.tx_frames - base, 3U * ARRAY_SIZE(seed), ARRAY_SIZE(seed),
		       "frames %u", R.tx_frames - base);
}

/* ---- hub queue alone --------------------------------------------------------------- */

ZTEST(peer_link, test_hub_queue_stale_pipe_yields)
{
	static struct remappr_hub hub; /* no bonds: heard() only clears the drop mark */
	struct remappr_plink_hub h;
	struct remappr_plink_hub_out o;
	const uint8_t f[3] = {REMAPPR_RADIO_REPORT_CTRL, 0, 0};

	remappr_plink_hub_init(&h);
	zassert_ok(remappr_plink_hub_push(&h, 1U, f, sizeof(f)));
	zassert_equal(remappr_plink_hub_next(&h, 0U, &o), REMAPPR_PLINK_HUB_ARM);
	zassert_equal(o.pipe, 1U);
	remappr_plink_hub_armed(&h, &o, 0U);
	zassert_ok(remappr_plink_hub_push(&h, 2U, f, sizeof(f)));
	zassert_equal(remappr_plink_hub_next(&h, 50000U, &o), REMAPPR_PLINK_HUB_IDLE);
	zassert_equal(remappr_plink_hub_next(&h, REMAPPR_PLINK_HUB_STALE_US, &o),
		      REMAPPR_PLINK_HUB_DROP);
	remappr_plink_hub_dropped(&h);
	zassert_equal(remappr_plink_hub_next(&h, REMAPPR_PLINK_HUB_STALE_US, &o),
		      REMAPPR_PLINK_HUB_ARM);
	zassert_equal(o.pipe, 2U, "pipe 1 stays shut until it is heard");
	remappr_plink_hub_armed(&h, &o, REMAPPR_PLINK_HUB_STALE_US);
	remappr_plink_hub_delivered(&h, 2U);
	remappr_plink_hub_heard(&h, &hub, 1U, REMAPPR_PLINK_HUB_STALE_US);
	zassert_equal(remappr_plink_hub_next(&h, REMAPPR_PLINK_HUB_STALE_US, &o),
		      REMAPPR_PLINK_HUB_ARM);
	zassert_equal(o.pipe, 1U, "the dropped frame is still owed");
}

/* HIL 2026-12-21: a member that vanished left the queue full, so its replacement
 * never got the pairing reply. */
ZTEST(peer_link, test_hub_queue_full_still_pairs)
{
	struct remappr_plink_hub h;
	struct remappr_plink_hub_out o;
	const uint8_t old[2] = {REMAPPR_RADIO_REPORT_CTRL, 0U};
	const uint8_t rsp[2] = {REMAPPR_RADIO_REPORT_PAIR, 7U};
	bool sent = false;

	remappr_plink_hub_init(&h);
	for (int i = 0; i < CONFIG_REMAPPR_PEER_LINK_HUB_DEPTH; i++) {
		zassert_ok(remappr_plink_hub_push(&h, 1U, old, sizeof(old)));
	}
	zassert_equal(remappr_plink_hub_push(&h, 1U, old, sizeof(old)), REMAPPR_RP_ENOSPC);
	zassert_ok(remappr_plink_hub_push(&h, REMAPPR_RADIO_PIPE_PAIRING, rsp, sizeof(rsp)));
	h.heard_us[REMAPPR_RADIO_PIPE_PAIRING] = 1000000U; /* only the new half is there */
	for (uint32_t t = 1000000U; t < 1500000U && !sent; t += 5000U) {
		h.heard_us[REMAPPR_RADIO_PIPE_PAIRING] = t;
		switch (remappr_plink_hub_next(&h, t, &o)) {
		case REMAPPR_PLINK_HUB_ARM:
			sent = o.pipe == REMAPPR_RADIO_PIPE_PAIRING;
			remappr_plink_hub_armed(&h, &o, t);
			break;
		case REMAPPR_PLINK_HUB_DROP:
			remappr_plink_hub_dropped(&h);
			break;
		default:
			break;
		}
	}
	zassert_true(sent, "the pairing reply is armed");
}

ZTEST(peer_link, test_hub_queue_session_reply_flushes)
{
	struct remappr_plink_hub h;
	struct remappr_plink_hub_out o;
	const uint8_t ctrl[3] = {REMAPPR_RADIO_REPORT_CTRL, 1, 1};
	const uint8_t rsp[3] = {REMAPPR_RADIO_REPORT_PAIR, 0, REMAPPR_PAIR_OP_SESSION_RSP};
	uint8_t big[REMAPPR_PLINK_FRAME_MAX + 1U] = {0};

	remappr_plink_hub_init(&h);
	zassert_ok(remappr_plink_hub_push(&h, 1U, ctrl, sizeof(ctrl)));
	zassert_ok(remappr_plink_hub_push(&h, 1U, ctrl, sizeof(ctrl)));
	remappr_plink_hub_echo(&h, 1U, 7U, 8U);
	zassert_ok(remappr_plink_hub_push(&h, 1U, rsp, sizeof(rsp)));
	zassert_equal(h.count, 1U);
	zassert_equal(remappr_plink_hub_next(&h, 0U, &o), REMAPPR_PLINK_HUB_ARM);
	zassert_equal(o.item, REMAPPR_PLINK_HUB_I_FRAME);
	zassert_equal(o.buf[0], 0U, "nothing more, no echo left");
	zassert_mem_equal(&o.buf[1], rsp, sizeof(rsp));
	zassert_equal(remappr_plink_hub_push(&h, 1U, big, sizeof(big)), REMAPPR_RP_ETOOLONG);
}

ZTEST(peer_link, test_hub_queue_frames_before_echo)
{
	struct remappr_plink_hub h;
	struct remappr_plink_hub_out o;
	const uint8_t f[3] = {REMAPPR_RADIO_REPORT_CTRL, 2, 2};

	remappr_plink_hub_init(&h);
	remappr_plink_hub_echo(&h, 1U, 0x11223344U, 0x55667788U);
	zassert_ok(remappr_plink_hub_push(&h, 1U, f, sizeof(f)));
	zassert_equal(remappr_plink_hub_next(&h, 0U, &o), REMAPPR_PLINK_HUB_ARM);
	zassert_equal(o.item, REMAPPR_PLINK_HUB_I_FRAME);
	zassert_equal(o.buf[0], REMAPPR_PLINK_F_MORE, "the echo is still owed");
	remappr_plink_hub_armed(&h, &o, 0U);
	remappr_plink_hub_delivered(&h, 1U);
	zassert_equal(remappr_plink_hub_next(&h, 0U, &o), REMAPPR_PLINK_HUB_ARM);
	zassert_equal(o.item, REMAPPR_PLINK_HUB_I_ECHO);
	zassert_equal(o.buf[0], REMAPPR_PLINK_F_ECHO);
	zassert_equal(o.len, 1U + REMAPPR_PLINK_ECHO_LEN);
	zassert_equal(o.buf[1], 0x44U);
	zassert_equal(o.buf[8], 0x55U);
}
