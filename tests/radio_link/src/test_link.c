/*
 * Device link core (§15/§16/§17) end-to-end against the REAL dongle hub
 * across a simulated air interface: channel scan -> beacon sync -> pairing
 * -> session -> slotted input TX, plus hop-follow, beacon loss/resync,
 * handshake retry, keepalive-vs-failsafe and the repeat policy. native_sim,
 * PSA via mbedTLS.
 *
 * Air model mirrors the M7.3b dongle glue: one beacon per period; downlink
 * (handshake) frames ride right behind the beacon on the pairing/beacon
 * address; both reach the device only when its receiver is tuned to the
 * period's hop channel. Device uplink reaches the hub on the period channel
 * (single shared clock, so the device's epoch offset is zero — offset math
 * is exercised separately with a skewed clock test).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/battery.h> /* REMAPPR_BATTERY_SOC_UNKNOWN */
#include <remappr/dongle_hub.h>
#include <remappr/radio_link.h>
#include <remappr/hid_report.h> /* REMAPPR_KBD_BASE_BITMAP_BYTES */

#include <string.h>

ZTEST_SUITE(radio_link, NULL, NULL, NULL, NULL, NULL);

/* The 2 Mbps tier grid (the nRF52840 product config): 250 µs x 32 = 8 ms. */
static const struct remappr_tdma_config grid = {
	.tick_us = 250,
	.ticks = 32,
	.kbd_every = 8,
	.kbd_phase = 6,
};
#define PERIOD_US 8000U

static const uint8_t allowed_channels[] = {2, 8, 14, 20, 26, 32, 38, 44,
					   50, 56, 62, 68};

static const struct remappr_hub_config hub_cfg = {
	.proto_min = 1,
	.proto_max = 1,
	.addr_base = {0xE7, 0xE7, 0xE7, 0xE7},
	.addr_prefix = {0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
};

/* ---- air model -------------------------------------------------------------- */

#define DOWNLINK_DEPTH 4
#define CTRL_LOG_DEPTH 12 /* room for a full §9.2 reply chain + margin */
#define KBD_LOG_DEPTH 16  /* hub keyboard reports, in arrival order */

struct air {
	struct remappr_hub hub;
	struct remappr_link link;

	uint32_t now;          /* shared µs clock; dongle epoch = now + skew */
	uint32_t skew;         /* dongle clock - device clock */
	uint32_t next_beacon;  /* device-clock time of the next beacon */

	bool beacons_jammed;   /* simulate total RF loss */
	bool drop_uplink;      /* eat the next device->hub frame */
	uint8_t drop_kbd;      /* eat this many KBD_STATE TXs, reported failed */
	uint8_t drop_ctrl;     /* eat this many §6 reply TXs, reported failed as
				* the ESB glue does (REMAPPR_PHY_TX_FAILED) */
	uint8_t kbd_all_up;    /* hub keyboard reports with every key up */
	bool hub_may_drop;     /* tolerate a negative hub rx (unbonded-pipe frame the
				* real glue drops) instead of asserting acts >= 0 */

	/* Own-TX RX deafness model (§15/§16): on real ESB every uplink flips the
	 * radio to PTX (a full esb_disable/esb_init) which deafens the device's PRX
	 * to the dongle's beacons. Modeled at period granularity: if the device
	 * transmitted during a period it is deaf to the NEXT period's beacon. */
	bool tx_deaf_model;    /* enable the deafness model (default off) */
	/* Channel model: an uplink on another channel than the dwell's is not
	 * heard (no ACK) instead of failing the test (default off: asserted). */
	bool chan_model;
	uint32_t wrong_channel_tx; /* uplinks the channel model dropped */
	bool tx_recent;        /* device transmitted in the period just elapsed */
	bool ack_uplink;       /* a delivered bonded uplink HW-ACKs (liveness feed) */
	/* Mouse-frame loss (§15 delivery): eat the next N mouse uplinks, or deliver
	 * the next one but lose its ACK. Either way the device gets the PHY's
	 * no-ACK verdict (remappr_link_note_tx_fail), as the real glue does on
	 * -EIO. */
	uint8_t drop_mouse;
	bool lose_mouse_ack;
	/* The same two knobs for gamepad uplinks (input-layout plan §7). */
	uint8_t drop_gamepad;
	bool lose_gamepad_ack;

	uint8_t dev_listen;    /* channel the device receiver is tuned to */
	bool dev_listening;
	bool dev_held;         /* the last TX held the radio transmitting */
	bool rx_follows_tx;    /* PHY: after an unheld TX the receiver sits on
				* the TX channel (phy_esb_dev returns to PRX there) */
	bool dwell_beacons;    /* the dongle beacons only at each dwell's start */
	uint32_t tx_busy_us;   /* PHY: an unheld TX keeps the radio off receive this
				* long (TX + ACK wait + PRX re-init; ~1.2 ms on HW) */
	uint32_t rx_back_us;   /* receive again from this time */
	uint32_t beacons_heard;
	uint32_t held_tx;      /* TXs that asked to hold */

	/* Dongle downlink queue (drained behind the next beacon). */
	uint8_t dl[DOWNLINK_DEPTH][REMAPPR_RADIO_PKT_MAX];
	uint8_t dl_len[DOWNLINK_DEPTH];
	uint8_t dl_count;

	/* Captured hub-side outputs. */
	uint8_t  last_kbd[REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t  last_kbd_full[REMAPPR_HUB_KBD_LEN]; /* + KBD_EXT bytes */
	uint8_t  kbd_full_seen[REMAPPR_HUB_KBD_LEN]; /* OR of every report */
	uint32_t kbd_reports;
	uint8_t  kbd_log[KBD_LOG_DEPTH][REMAPPR_RADIO_KBD_PAYLOAD];
	struct remappr_radio_mouse last_mouse;
	uint32_t mouse_reports;
	int32_t mouse_dx_sum;  /* motion the hub reported, summed */
	uint16_t last_consumer;
	uint32_t consumer_reports;
	uint8_t  last_system;
	uint32_t system_reports;
	uint8_t  last_gamepad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];
	uint32_t gamepad_reports;

	/* Captured bonds. */
	struct remappr_hub_bond hub_bond;
	bool hub_bond_seen;
	struct remappr_link_bond dev_bond;
	bool dev_bond_seen;
	bool dev_bond_cleared;  /* device emitted ACT_BOND_CLEAR (§17 re-arm) */
	/* Remembered channels the device asked to persist (ACT_CHMEM_STORE). */
	struct remappr_link_chanmem chmem;
	uint32_t chmem_stores;

	uint32_t uplink_frames; /* every device TX that reached the hub */

	/* §6 relay CTRL reply the hub decoded off a device uplink. */
	uint8_t  last_ctrl[REMAPPR_RADIO_CTRL_MAX];
	uint8_t  last_ctrl_len;
	uint32_t ctrl_reports;
	/* Ordered log of every CTRL reply the hub decoded, so a §9.2 FRAG chain can
	 * be checked for in-order arrival (not just the last frame). */
	uint8_t  ctrl_log[CTRL_LOG_DEPTH][REMAPPR_RADIO_CTRL_MAX];
	uint8_t  ctrl_log_len[CTRL_LOG_DEPTH];
};

static void capture_hub(struct air *a, int acts,
			const struct remappr_hub_out *out)
{
	zassert_true(acts >= 0, "hub action err %d", acts);
	if (acts & REMAPPR_HUB_ACT_KBD_REPORT) {
		static const uint8_t none[REMAPPR_HUB_KBD_LEN];

		a->kbd_all_up += memcmp(out->kbd, none, sizeof(none)) == 0 ? 1U : 0U;
		memcpy(a->last_kbd, out->kbd, sizeof(a->last_kbd));
		memcpy(a->last_kbd_full, out->kbd, sizeof(a->last_kbd_full));
		for (size_t i = 0; i < sizeof(a->kbd_full_seen); i++) {
			a->kbd_full_seen[i] |= out->kbd[i];
		}
		if (a->kbd_reports < KBD_LOG_DEPTH) {
			memcpy(a->kbd_log[a->kbd_reports], out->kbd, sizeof(a->last_kbd));
		}
		a->kbd_reports++;
	}
	if (acts & REMAPPR_HUB_ACT_MOUSE_REPORT) {
		a->last_mouse = out->mouse;
		a->mouse_reports++;
		a->mouse_dx_sum += out->mouse.dx;
	}
	if (acts & REMAPPR_HUB_ACT_CONSUMER) {
		a->last_consumer = out->consumer;
		a->consumer_reports++;
	}
	if (acts & REMAPPR_HUB_ACT_SYSTEM) {
		a->last_system = out->system;
		a->system_reports++;
	}
	if (acts & REMAPPR_HUB_ACT_GAMEPAD) {
		memcpy(a->last_gamepad, out->gamepad, sizeof(a->last_gamepad));
		a->gamepad_reports++;
	}
	if (acts & REMAPPR_HUB_ACT_CTRL_RX) {
		if (a->ctrl_reports < CTRL_LOG_DEPTH) {
			memcpy(a->ctrl_log[a->ctrl_reports], out->ctrl,
			       out->ctrl_len);
			a->ctrl_log_len[a->ctrl_reports] = out->ctrl_len;
		}
		memcpy(a->last_ctrl, out->ctrl, out->ctrl_len);
		a->last_ctrl_len = out->ctrl_len;
		a->ctrl_reports++;
	}
	if (acts & REMAPPR_HUB_ACT_TX) {
		zassert_true(a->dl_count < DOWNLINK_DEPTH);
		memcpy(a->dl[a->dl_count], out->tx, out->tx_len);
		a->dl_len[a->dl_count] = out->tx_len;
		a->dl_count++;
	}
	if (acts & REMAPPR_HUB_ACT_BOND_STORE) {
		a->hub_bond = *out->bond;
		a->hub_bond_seen = true;
	}
}

static void capture_link(struct air *a, int acts,
			 const struct remappr_link_out *out)
{
	zassert_true(acts >= 0, "link action err %d", acts);
	/* The glue sends first, then retunes (radio_link.c execute_actions). A
	 * held TX leaves the radio transmitting: deaf until a listen, or a TX
	 * without the hold, puts it back on receive. */
	if (acts & REMAPPR_LINK_ACT_TX) {
		if (out->tx_hold) {
			a->held_tx++;
			if (!a->dev_held) {
				a->dev_held = true;
				a->dev_listening = false;
			}
		} else if (a->dev_held) {
			a->dev_held = false;
			a->dev_listening = true;
		}
		if (!out->tx_hold && a->rx_follows_tx) {
			a->dev_listen = out->tx_channel;
		}
		if (!out->tx_hold && a->tx_busy_us != 0U) {
			a->rx_back_us = a->now + a->tx_busy_us;
		}
	}
	if (acts & REMAPPR_LINK_ACT_LISTEN) {
		a->dev_listen = out->listen_channel;
		a->dev_listening = true;
		a->dev_held = false;
	}
	if (acts & REMAPPR_LINK_ACT_BOND_STORE) {
		a->dev_bond = out->bond;
		a->dev_bond_seen = true;
	}
	if (acts & REMAPPR_LINK_ACT_BOND_CLEAR) {
		a->dev_bond_cleared = true;
	}
	if (acts & REMAPPR_LINK_ACT_CHMEM_STORE) {
		a->chmem = *remappr_link_chanmem(&a->link);
		a->chmem_stores++;
	}
}

static void deliver_to_link(struct air *a, const uint8_t *data, size_t len)
{
	struct remappr_link_out out;
	int acts = remappr_link_rx(&a->link, data, len, a->now, &out);

	capture_link(a, acts, &out);
}

static void deliver_to_hub(struct air *a, uint8_t pipe, const uint8_t *data,
			   size_t len)
{
	struct remappr_hub_out out;
	int acts = remappr_hub_rx(&a->hub, pipe, data, len, a->now / 1000U,
				  a->now, &out);

	if (acts < 0 && a->hub_may_drop) {
		return; /* unbonded-pipe / rejected frame — the real glue drops it */
	}
	capture_hub(a, acts, &out);
}

/* Advance the simulation by whole beacon periods. */
static void air_run(struct air *a, uint32_t periods)
{
	for (uint32_t p = 0; p < periods; p++) {
		/* --- the beacon instant (tick 0) --- */
		a->now = a->next_beacon;

		uint32_t epoch = a->now + a->skew;
		uint32_t pi = epoch / PERIOD_US;
		/* §16: the channel advances once per HOP_PERIODS-period dwell, so
		 * the device predicts (and transmits on) the dwell channel. */
		uint8_t ch = remappr_hub_channel(&a->hub,
						 pi / REMAPPR_RADIO_HOP_PERIODS);
		uint8_t beacon[REMAPPR_RADIO_BEACON_WIRE_MAX];
		int blen = remappr_hub_beacon(&a->hub, epoch, beacon,
					      sizeof(beacon));

		zassert_true(blen > 0);

		/* §16 own-TX deafness: a device that transmitted last period was
		 * flipping its radio to PTX and misses this period's beacon. */
		bool deaf = a->tx_deaf_model && a->tx_recent;
		bool heard = !a->beacons_jammed && a->dev_listening &&
			     a->dev_listen == ch && !deaf &&
			     (!a->dwell_beacons || pi % REMAPPR_RADIO_HOP_PERIODS == 0U) &&
			     (a->tx_busy_us == 0U || (int32_t)(a->now - a->rx_back_us) >= 0);

		if (heard) {
			a->beacons_heard++;
			deliver_to_link(a, beacon, (size_t)blen);
			/* Downlink frames ride right behind the beacon. */
			for (uint8_t i = 0; i < a->dl_count; i++) {
				deliver_to_link(a, a->dl[i], a->dl_len[i]);
			}
		}
		a->dl_count = 0; /* sent (or lost with the beacon) */
		a->tx_recent = false; /* re-armed below if the device transmits */

		/* Dongle failsafe rides the beacon cadence (M7.3b glue). */
		struct remappr_hub_out hout;
		int hacts = remappr_hub_tick(&a->hub, a->now + a->skew, &hout);

		capture_hub(a, hacts, &hout);

		/* --- the device's slots within this period --- */
		uint32_t period_end = a->next_beacon + PERIOD_US;

		for (int guard = 0; guard < 64; guard++) {
			uint32_t at;

			zassert_equal(remappr_link_next_wakeup(&a->link, a->now,
							       &at),
				      REMAPPR_RP_OK);
			if ((uint32_t)(at - a->now) >=
			    (uint32_t)(period_end - a->now)) {
				break; /* next event is beyond this period */
			}

			a->now = at;

			struct remappr_link_out lout;
			int lacts = remappr_link_service(&a->link, a->now,
							 &lout);

			capture_link(a, lacts, &lout);

			if ((lacts & REMAPPR_LINK_ACT_TX) && a->chan_model &&
			    lout.tx_channel != ch) {
				a->wrong_channel_tx++;
				a->tx_recent = true;
				remappr_link_note_tx_fail(&a->link, lout.tx_channel);
				lacts &= ~REMAPPR_LINK_ACT_TX;
			}
			if (lacts & REMAPPR_LINK_ACT_TX) {
				zassert_equal(lout.tx_channel, ch,
					      "TX on channel %u, period uses %u",
					      lout.tx_channel, ch);
				/* The radio flipped to PTX -> deaf to the next beacon. */
				a->tx_recent = true;
				if (lout.tx[0] == REMAPPR_RADIO_REPORT_KBD_STATE &&
				    a->drop_kbd > 0U) {
					a->drop_kbd--;
					remappr_link_note_tx_fail(&a->link,
								  lout.tx_channel);
					continue;
				}
				if (lout.tx[0] == REMAPPR_RADIO_REPORT_CTRL &&
				    a->drop_ctrl > 0U) {
					a->drop_ctrl--;
					remappr_link_note_tx_fail(&a->link,
								  lout.tx_channel);
					continue;
				}
				bool mouse = lout.tx[0] == REMAPPR_RADIO_REPORT_MOUSE;
				bool pad = lout.tx[0] == REMAPPR_RADIO_REPORT_GAMEPAD;
				uint8_t *drop = mouse ? &a->drop_mouse
					      : pad  ? &a->drop_gamepad
						     : NULL;
				bool *lose = mouse ? &a->lose_mouse_ack
					   : pad  ? &a->lose_gamepad_ack
						  : NULL;

				if (drop != NULL && *drop > 0U) {
					(*drop)--;
					remappr_link_note_tx_fail(&a->link,
								  lout.tx_channel);
				} else if (lose != NULL && *lose) {
					*lose = false;
					a->uplink_frames++;
					deliver_to_hub(a, lout.tx_pipe, lout.tx,
						       lout.tx_len);
					remappr_link_note_tx_fail(&a->link,
								  lout.tx_channel);
				} else if (a->drop_uplink) {
					a->drop_uplink = false;
				} else {
					a->uplink_frames++;
					deliver_to_hub(a, lout.tx_pipe, lout.tx,
						       lout.tx_len);
					/* HW-ACK liveness: a bonded uplink that reached a
					 * live hub refreshes beacon supervision, exactly as
					 * the real glue does on REMAPPR_PHY_TX_ACKED. A jammed
					 * (dead) hub cannot ACK, so it never refreshes. */
					if (a->ack_uplink && !a->beacons_jammed &&
					    lout.tx_pipe != REMAPPR_RADIO_PIPE_PAIRING) {
						remappr_link_tx_acked(&a->link,
								      a->now);
					}
				}
			}
		}

		a->next_beacon = period_end;
		a->now = a->next_beacon; /* park at the boundary */
	}
}

static void air_init(struct air *a, uint32_t skew,
		     const struct remappr_link_bond *dev_bond,
		     const struct remappr_hub_bond *hub_bonds,
		     size_t hub_bond_count, uint8_t device_type)
{
	memset(a, 0, sizeof(*a));
	a->skew = skew;
	/* First beacon at one full period so "skewed epoch" stays positive. */
	a->next_beacon = PERIOD_US;

	zassert_equal(remappr_hub_init(&a->hub, &hub_cfg, allowed_channels,
				       ARRAY_SIZE(allowed_channels), 8U,
				       hub_bonds, hub_bond_count),
		      REMAPPR_RP_OK);

	const struct remappr_link_config cfg = {
		.device_type = device_type,
		.proto_min = 1,
		.proto_max = 1,
		.tdma = grid,
		/* Pin the classic 16 x 8 ms supervision window (128 ms) so these timing
		 * tests stay independent of the production default, which is larger to
		 * ride out §16 hop-rendezvous gaps (REMAPPR_LINK_BEACON_LOSS_US_DEFAULT). */
		.beacon_loss_us = 128000U,
	};

	zassert_equal(remappr_link_init(&a->link, &cfg, dev_bond),
		      REMAPPR_RP_OK);
}

static void air_teardown(struct air *a)
{
	remappr_link_reset(&a->link);
	remappr_hub_reset(&a->hub);
}

/* Scan budget: the device dwells 2 periods per candidate over the full band
 * while the hub cycles 8 channels — give alignment plenty of room. */
#define SCAN_PERIODS 600U

static void run_until_linked(struct air *a, uint32_t max_periods)
{
	for (uint32_t i = 0; i < max_periods; i++) {
		if (remappr_link_state_get(&a->link) == REMAPPR_LINK_LINKED) {
			return;
		}
		air_run(a, 1);
	}
	zassert_equal(remappr_link_state_get(&a->link), REMAPPR_LINK_LINKED,
		      "not linked after %u periods", max_periods);
}

/* Drive a factory-new device all the way to LINKED. */
static void pair_to_linked(struct air *a, uint8_t device_type)
{
	air_init(a, 0, NULL, NULL, 0, device_type);

	zassert_true(remappr_hub_pair_window(&a->hub, true) >=
		     REMAPPR_RADIO_PIPE_FIRST);
	zassert_equal(remappr_link_pair_start(&a->link, true), REMAPPR_RP_OK);

	run_until_linked(a, SCAN_PERIODS);

	zassert_true(a->hub_bond_seen);
	zassert_true(a->dev_bond_seen);
	zassert_equal(a->hub_bond.pipe, a->dev_bond.link.pipe);
	zassert_mem_equal(a->hub_bond.ltk, a->dev_bond.ltk,
			  REMAPPR_RADIO_LTK_LEN);
	zassert_equal(a->dev_bond.version, 1);
	/* The node learned its own RUCP §6 short-id at pairing: it equals the
	 * assigned pipe and matches the dongle's assignment (no wire field). */
	zassert_equal(remappr_link_self_short_id(&a->link),
		      a->dev_bond.link.pipe);
	zassert_equal(remappr_link_self_short_id(&a->link),
		      a->hub_bond.short_id);
}

/* ---- tests -------------------------------------------------------------------- */

ZTEST(radio_link, test_pair_session_link)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	/* One pairing per window (§17): the hub shut it. */
	zassert_false(a.hub.pair_window);
	air_teardown(&a);
}

ZTEST(radio_link, test_no_pairing_when_window_shut)
{
	struct air a;

	air_init(&a, 0, NULL, NULL, 0, REMAPPR_RADIO_DEV_KEYBOARD);
	/* Device armed, hub window NOT open. */
	zassert_equal(remappr_link_pair_start(&a.link, true), REMAPPR_RP_OK);

	air_run(&a, SCAN_PERIODS / 2U);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_UNPAIRED);
	zassert_equal(a.uplink_frames, 0, "device transmitted while unpaired");
	air_teardown(&a);
}

ZTEST(radio_link, test_resume_from_bond)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	struct remappr_link_bond dev_bond = a.dev_bond;
	struct remappr_hub_bond hub_bond = a.hub_bond;

	air_teardown(&a);

	/* Both sides reboot from their persisted bonds — and with a skewed
	 * dongle clock, so the epoch-offset math is exercised. */
	air_init(&a, 0x12345678U, &dev_bond, &hub_bond, 1,
		 REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(remappr_link_state_get(&a.link),
		      REMAPPR_LINK_SEARCHING);

	run_until_linked(&a, SCAN_PERIODS);
	air_teardown(&a);
}

/* The node learns and persists its own RUCP §6 short relay address (#4
 * prerequisite): 0 while unbonded, == the dongle-assigned pipe after pairing,
 * and retained across a reboot from the stored bond. */
ZTEST(radio_link, test_self_short_id)
{
	struct air a;

	/* Factory-new, unbonded: no address assigned yet. */
	air_init(&a, 0, NULL, NULL, 0, REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(remappr_link_self_short_id(&a.link), 0U,
		      "unbonded node must report short-id 0");
	zassert_equal(remappr_link_self_short_id(NULL), 0U);
	air_teardown(&a);

	/* After pairing: a valid 1..7 short-id, equal to the dongle's. */
	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	uint16_t sid = remappr_link_self_short_id(&a.link);

	zassert_between_inclusive(sid, REMAPPR_RADIO_PIPE_FIRST, 7U,
				  "short-id must be a valid 1..7 pipe");
	zassert_equal(sid, a.hub_bond.short_id);

	/* Persisted: reboot from the stored bond and the address is retained. */
	struct remappr_link_bond dev_bond = a.dev_bond;
	struct remappr_hub_bond hub_bond = a.hub_bond;

	air_teardown(&a);
	air_init(&a, 0x12345678U, &dev_bond, &hub_bond, 1,
		 REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(remappr_link_self_short_id(&a.link), sid,
		      "short-id must survive a reboot from the persisted bond");
	air_teardown(&a);
}

/* P1 re-pair: remappr_link_unpair() is the missing LINKED -> UNPAIRED+armed
 * transition. A bonded node only ever RESUMES its session today; this proves
 * the runtime path back to the factory-new, pairing-armed state. */
ZTEST(radio_link, test_unpair_returns_to_armed_unpaired)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	zassert_not_equal(remappr_link_self_short_id(&a.link), 0);

	zassert_equal(remappr_link_unpair(&a.link), REMAPPR_RP_OK);

	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_UNPAIRED,
		      "unpair must return to UNPAIRED");
	zassert_false(a.link.bonded, "bond must be cleared");
	zassert_true(a.link.want_pair, "must be re-armed for a fresh pair");
	zassert_equal(remappr_link_chanmem(&a.link)->map_count, 0,
		      "remembered channels go with the bond");
	zassert_equal(remappr_link_self_short_id(&a.link), 0,
		      "short-id must be cleared");
	zassert_equal(a.link.bond.link.pipe, 0, "stale bond pipe must be zeroed");

	/* Idempotent: a second unpair is a clean no-op that stays armed. */
	zassert_equal(remappr_link_unpair(&a.link), REMAPPR_RP_OK);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_UNPAIRED);
	zassert_true(a.link.want_pair);

	air_teardown(&a);
}

/* P1 re-pair end-to-end: a node bonded to dongle #1, after unpair, TOFU-pairs
 * to a brand-new replacement dongle (fresh hub, no stored bonds) WITHOUT a
 * reboot — and negotiates a fresh LTK rather than reviving the dead bond. */
ZTEST(radio_link, test_repair_to_new_dongle)
{
	struct air a;

	/* Bond to the first dongle. */
	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	uint8_t old_ltk[REMAPPR_RADIO_LTK_LEN];

	memcpy(old_ltk, a.dev_bond.ltk, sizeof(old_ltk));

	/* Forget it (the node never reboots). */
	zassert_equal(remappr_link_unpair(&a.link), REMAPPR_RP_OK);

	/* The replacement dongle: same air/clock, fresh hub with no bonds and an
	 * open pairing window. Clear the prior bond captures so we observe the
	 * NEW pairing, not the old one. */
	zassert_equal(remappr_hub_init(&a.hub, &hub_cfg, allowed_channels,
				       ARRAY_SIZE(allowed_channels), 8U, NULL, 0),
		      REMAPPR_RP_OK);
	a.hub_bond_seen = false;
	a.dev_bond_seen = false;
	zassert_true(remappr_hub_pair_window(&a.hub, true) >=
		     REMAPPR_RADIO_PIPE_FIRST);

	/* The armed node rendezvouses with the new beacon and pairs afresh. */
	run_until_linked(&a, SCAN_PERIODS);

	zassert_true(a.dev_bond_seen, "node must re-bond to the new dongle");
	zassert_true(a.hub_bond_seen);
	zassert_mem_equal(a.hub_bond.ltk, a.dev_bond.ltk, REMAPPR_RADIO_LTK_LEN);
	zassert_true(memcmp(a.dev_bond.ltk, old_ltk, sizeof(old_ltk)) != 0,
		     "re-pair must negotiate a fresh LTK, not the old bond");
	zassert_equal(remappr_link_self_short_id(&a.link),
		      a.dev_bond.link.pipe);
	air_teardown(&a);
}

/* §17 re-pair fallback (B): a node that boots/flaps with a bond the dongle no
 * longer honors (host CLEARed/FORGOT it, or it's a replacement dongle) hears the
 * beacon, tries to resume, and after a bounded run of UNANSWERED resumes forgets
 * its bond and re-arms pairing on its own — no reboot/chip-erase. The glue is
 * told to drop the persisted bond (ACT_BOND_CLEAR). */
ZTEST(radio_link, test_resume_failure_keeps_bond)
{
	struct air a;

	/* A real bond from a prior pairing... */
	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	struct remappr_link_bond dev_bond = a.dev_bond;

	air_teardown(&a);

	/* ...but now the dongle has NO bond for it (forgot it while the node was
	 * away). The node keeps its bond — only a hand pairing changes it — and
	 * backs its resumes off instead of re-arming pairing on its own. */
	air_init(&a, 0, &dev_bond, NULL, 0, REMAPPR_RADIO_DEV_KEYBOARD);
	a.link.cfg.resume_backoff_after = 4U; /* shrink for a fast, deterministic test */
	a.hub_may_drop = true; /* the hub has no bond for our pipe -> it drops resumes */

	for (uint32_t i = 0; i < 2U * SCAN_PERIODS; i++) {
		air_run(&a, 1);
		zassert_not_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_UNPAIRED,
				  "re-armed pairing on its own at period %u", i);
	}
	zassert_false(a.dev_bond_cleared, "the persisted bond must stay");
	zassert_true(a.link.bonded);
	zassert_true(a.link.resume_fail >= 4U, "resumes were tried and went unanswered");

	/* Backed off: over 1 s of air (125 periods) at most a couple of resumes. */
	uint32_t before = a.link.resume_fail;

	air_run(&a, 125U);
	zassert_true(a.link.resume_fail - before <= 2U, "resumes slowed (%u in 1 s)",
		     a.link.resume_fail - before);
	air_teardown(&a);
}

/* §17 re-pair fast-path (A): a LINKED node that receives a SEALED dongle REVOKE
 * (the dongle forgot it — host CLEAR/FORGET) drops its bond and re-arms at once,
 * no resume-failure wait. The hub seals it with the live session; the node opens
 * + authenticates it. */
ZTEST(radio_link, test_dongle_revoke_rearms_pairing)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	uint8_t pipe = a.dev_bond.link.pipe;

	/* The dongle seals a REVOKE toward the (online) node. */
	struct remappr_hub_out hout;

	zassert_equal(remappr_hub_revoke(&a.hub, pipe, &hout),
		      REMAPPR_HUB_ACT_TX, "hub seals a REVOKE for an online pipe");

	/* The node opens it, authenticates it, and re-arms. */
	struct remappr_link_out lout;
	int lacts = remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);

	zassert_true(lacts & REMAPPR_LINK_ACT_BOND_CLEAR,
		     "node must re-arm on an authenticated REVOKE (%d)", lacts);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_UNPAIRED);
	zassert_true(a.link.want_pair, "re-armed for a fresh pair");
	zassert_false(a.link.bonded, "bond cleared");
	zassert_equal(remappr_link_self_short_id(&a.link), 0);
	air_teardown(&a);
}

/* A forged/tampered REVOKE must NOT unpair the node — the MIC fails, so it is
 * ignored and the link stays up (anti-spoof: only the real dongle can revoke). */
ZTEST(radio_link, test_forged_revoke_ignored)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	uint8_t pipe = a.dev_bond.link.pipe;

	struct remappr_hub_out hout;

	zassert_equal(remappr_hub_revoke(&a.hub, pipe, &hout), REMAPPR_HUB_ACT_TX);

	/* Flip a payload/MIC byte: the node's session-open must reject it. */
	hout.tx[hout.tx_len - 1U] ^= 0x40U;

	struct remappr_link_out lout;
	int lacts = remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);

	/* MIC failure -> a negative reject, never an action (do not bit-test a
	 * negative return: its sign bits would alias the action mask). */
	zassert_true(lacts < 0, "a forged REVOKE must be rejected, got %d", lacts);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
		      "link must stay up on a forged REVOKE");
	zassert_true(a.link.bonded, "bond must survive a forged REVOKE");
	/* §20: the lifetime MIC-failure statistic counts it (the session's own
	 * mic_fail_count is the abuse limiter's per-window count, not this). */
	zassert_equal(a.link.stat_mic_fail, 1U, "forged downlink counted");
	air_teardown(&a);
}

ZTEST(radio_link, test_kbd_typing_and_repeats)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0x02 /* LShift */};

	nkro[1] = 0x10; /* usage 0x04 'a' */

	uint32_t frames_before = a.uplink_frames;
	uint32_t reports_before = a.kbd_reports;

	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 1);

	/* k = 3 repeats hit the air within one period (4 owned slots); the
	 * hub's dedupe emits ONE report. */
	zassert_equal(a.uplink_frames - frames_before, 3U,
		      "expected 3 repeats, saw %u",
		      a.uplink_frames - frames_before);
	zassert_equal(a.kbd_reports - reports_before, 1U);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));

	/* The next period adds only the 125 Hz keepalive — and the hub's
	 * dedupe still emits nothing new. */
	air_run(&a, 1);
	zassert_equal(a.kbd_reports - reports_before, 1U);

	/* Release: back to all-up, again exactly one report. */
	uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	zassert_equal(remappr_link_input_kbd(&a.link, up), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_kbd, up, sizeof(up));
	air_teardown(&a);
}

ZTEST(radio_link, test_keepalive_holds_failsafe)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[1] = 0x10;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));

	/* Idle for 3x the failsafe window: keepalives must keep the key
	 * held (no spurious release report). */
	uint32_t reports_before = a.kbd_reports;

	air_run(&a, 40); /* 320 ms */
	zassert_equal(a.kbd_reports, reports_before,
		      "failsafe fired despite keepalives");
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));

	/* Kill the device (stop servicing it): the hub failsafe releases. */
	a.beacons_jammed = true; /* device unsyncs and stops transmitting */
	air_run(&a, 40);

	uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	zassert_mem_equal(a.last_kbd, up, sizeof(up),
			  "failsafe did not release the stuck key");
	air_teardown(&a);
}

/* Audit #52: a held key keeps alive at REMAPPR_RADIO_KEEPALIVE_HELD_US_MAX, so
 * two lost keepalives cannot reach the 100 ms failsafe; all-up idles at the
 * configured (slower) cadence. */
ZTEST(radio_link, test_held_key_keepalive_faster)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	const uint32_t window = 20U; /* periods = 160 ms */

	nkro[1] = 0x10;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 2);

	uint32_t before = a.uplink_frames;

	air_run(&a, window);
	const uint32_t held = a.uplink_frames - before;

	zassert_equal(remappr_link_input_kbd(&a.link, up), REMAPPR_RP_OK);
	air_run(&a, 2);
	before = a.uplink_frames;
	air_run(&a, window);
	const uint32_t idle = a.uplink_frames - before;

	const uint32_t span_us = window * PERIOD_US;

	zassert_true(held >= span_us / REMAPPR_RADIO_KEEPALIVE_HELD_US_MAX - 1U,
		     "held: %u keepalives in %u us", held, span_us);
	zassert_true(idle <= span_us / REMAPPR_RADIO_KEEPALIVE_US_DEFAULT + 1U,
		     "idle: %u keepalives in %u us", idle, span_us);
	zassert_true(held > idle);
	air_teardown(&a);
}

/* Device-config plan, step 2 (TBL_RADIO): set_tuning changes the live config
 * the TX policy and supervision read, and 0 restores each default. */
ZTEST(radio_link, test_set_tuning_live_and_defaults)
{
	struct remappr_link link;
	const struct remappr_link_config cfg = {
		.device_type = REMAPPR_RADIO_DEV_KEYBOARD,
		.proto_min = 1,
		.proto_max = 1,
	};

	zassert_equal(remappr_link_init(&link, &cfg, NULL), REMAPPR_RP_OK);
	remappr_link_set_tuning(&link, 80000U, 2000000U, 5U);
	zassert_equal(link.cfg.kbd_tx.keepalive_us, 80000U);
	zassert_equal(link.cfg.beacon_loss_us, 2000000U);
	zassert_equal(link.cfg.kbd_tx.repeats, 5U);
	zassert_equal(link.cfg.input_repeats, 5U);

	/* The policy holds a pointer to the config, so it sees the new period. */
	remappr_kbd_tx_sent(&link.kbd_tx, 1000U);
	zassert_false(remappr_kbd_tx_due(&link.kbd_tx, 1000U + 79999U));
	zassert_true(remappr_kbd_tx_due(&link.kbd_tx, 1000U + 80000U));
	remappr_kbd_tx_change(&link.kbd_tx);
	zassert_equal(link.kbd_tx.pending, 5U);

	remappr_link_set_tuning(&link, 0U, 0U, 0U);
	zassert_equal(link.cfg.kbd_tx.keepalive_us, REMAPPR_RADIO_KEEPALIVE_US_DEFAULT);
	zassert_equal(link.cfg.beacon_loss_us, REMAPPR_LINK_BEACON_LOSS_US_DEFAULT);
	zassert_equal(link.cfg.kbd_tx.repeats, REMAPPR_RADIO_KBD_REPEATS_DEFAULT);
	zassert_equal(link.cfg.input_repeats, REMAPPR_LINK_INPUT_REPEATS_DEFAULT);
	remappr_link_reset(&link);
}

/* A tuned repeat count reaches the air: k = 2 sends per change, not 3. */
ZTEST(radio_link, test_set_tuning_repeats_on_air)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	/* Keep the pinned 128 ms supervision; only the repeats change. */
	remappr_link_set_tuning(&a.link, 0U, 128000U, 2U);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[1] = 0x10;

	uint32_t frames_before = a.uplink_frames;

	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 1);
	zassert_equal(a.uplink_frames - frames_before, 2U,
		      "expected 2 repeats, saw %u", a.uplink_frames - frames_before);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));
	air_teardown(&a);
}

/* Feed @p n keyboard states back to back (no slot in between), as the engine
 * does for an instant tap or a macro, then let the link drain them. */
static void kbd_burst(struct air *a, const uint8_t (*states)[REMAPPR_RADIO_KBD_PAYLOAD],
		      size_t n, uint32_t periods)
{
	for (size_t i = 0; i < n; i++) {
		zassert_equal(remappr_link_input_kbd(&a->link, states[i]), REMAPPR_RP_OK);
	}
	air_run(a, periods);
}

/* Linked and idle, with every report so far accounted: @return the log index
 * the next hub keyboard report lands at. */
static uint32_t kbd_settle(struct air *a)
{
	air_run(a, 2);
	return a->kbd_reports;
}

/* An instant tap — the press and its release handed over in the same instant —
 * reaches the dongle as a press then a release. The press used to be
 * overwritten by the release before its first owner slot and never sent. */
ZTEST(radio_link, test_kbd_instant_tap_not_collapsed)
{
	static const uint8_t tap[2][REMAPPR_RADIO_KBD_PAYLOAD] = {
		{0, 0x10}, /* usage 0x04 down */
		{0},       /* all up */
	};
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint32_t base = kbd_settle(&a);

	kbd_burst(&a, tap, ARRAY_SIZE(tap), 3);
	zassert_equal(a.kbd_reports - base, 2U, "saw %u reports", a.kbd_reports - base);
	zassert_mem_equal(a.kbd_log[base], tap[0], sizeof(tap[0]), "press lost");
	zassert_mem_equal(a.kbd_log[base + 1U], tap[1], sizeof(tap[1]));
	air_teardown(&a);
}

/* With HW ACKs the next state follows as soon as the one before it is delivered,
 * not after its k repeats: the whole tap fits in one period's owner slots. */
ZTEST(radio_link, test_kbd_queue_advances_on_ack)
{
	static const uint8_t tap[2][REMAPPR_RADIO_KBD_PAYLOAD] = {{0, 0x10}, {0}};
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;

	uint32_t base = kbd_settle(&a);
	uint32_t frames = a.uplink_frames;

	kbd_burst(&a, tap, ARRAY_SIZE(tap), 1);
	zassert_equal(a.kbd_reports - base, 2U, "tap not delivered within one period");
	zassert_mem_equal(a.kbd_log[base], tap[0], sizeof(tap[0]));
	/* 1 ACKed press + the release's 3 repeats = the period's 4 owner slots. */
	zassert_equal(a.uplink_frames - frames, 4U, "saw %u uplinks",
		      a.uplink_frames - frames);
	air_teardown(&a);
}

/* A macro's taps (F17 down/up, F18 down/up) all reach the dongle, in order. */
ZTEST(radio_link, test_kbd_macro_burst_in_order)
{
	static const uint8_t steps[4][REMAPPR_RADIO_KBD_PAYLOAD] = {
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01}, /* 0x6C F17 */
		{0},
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02}, /* 0x6D F18 */
		{0},
	};
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint32_t base = kbd_settle(&a);

	kbd_burst(&a, steps, ARRAY_SIZE(steps), 6);
	zassert_equal(a.kbd_reports - base, 4U, "saw %u reports", a.kbd_reports - base);
	for (uint32_t i = 0; i < 4U; i++) {
		zassert_mem_equal(a.kbd_log[base + i], steps[i], sizeof(steps[i]),
				  "step %u out of order", i);
	}
	air_teardown(&a);
}

/* More states than the queue holds: the oldest ones keep their place and the
 * overflow folds into the newest entry, so the final state always lands. */
ZTEST(radio_link, test_kbd_queue_overflow_keeps_latest)
{
	const uint32_t n = REMAPPR_LINK_KBD_QUEUE_DEPTH + 3U;
	uint8_t states[REMAPPR_LINK_KBD_QUEUE_DEPTH + 3U][REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct air a;

	for (uint32_t i = 0; i < n; i++) {
		states[i][1] = (uint8_t)(i + 1U); /* distinct key sets */
	}
	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;

	uint32_t base = kbd_settle(&a);

	kbd_burst(&a, (const uint8_t (*)[REMAPPR_RADIO_KBD_PAYLOAD])states, n, 6);
	/* The one on the air + a full queue, the last entry holding the final state. */
	zassert_equal(a.kbd_reports - base, REMAPPR_LINK_KBD_QUEUE_DEPTH + 1U,
		      "saw %u reports", a.kbd_reports - base);
	zassert_mem_equal(a.kbd_log[base], states[0], sizeof(states[0]));
	zassert_mem_equal(a.last_kbd, states[n - 1U], sizeof(states[0]), "final state lost");
	air_teardown(&a);
}

ZTEST(radio_link, test_beacon_loss_and_resync)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(a.link.stat_resync, 0, "no resync while linked");

	/* RF blackout -> the device falls back to the channel hunt. */
	a.beacons_jammed = true;
	air_run(&a, 32); /* > 128 ms loss threshold */
	zassert_equal(remappr_link_state_get(&a.link),
		      REMAPPR_LINK_SEARCHING);
	zassert_equal(a.link.stat_resync, 1,
		      "§20 resync counter tracks the LINKED->SEARCHING tear");

	/* RF back -> re-sync, fresh session, typing works again. */
	a.beacons_jammed = false;
	run_until_linked(&a, SCAN_PERIODS);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[2] = 0x01;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));
	air_teardown(&a);
}

/* A short sync loss resumes on the session the dongle still holds: no
 * handshake (the session counters continue), and typing works at once. */
ZTEST(radio_link, test_short_loss_resumes_on_session)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	air_run(&a, 8);
	const uint32_t tx_before =
		a.link.session.dir[REMAPPR_SESSION_INPUT].tx_counter;

	zassert_true(tx_before > 0U, "the link sent input frames");
	a.beacons_jammed = true;
	air_run(&a, 32);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_SEARCHING);
	a.beacons_jammed = false;
	for (uint32_t p = 0; p < SCAN_PERIODS &&
			     remappr_link_state_get(&a.link) != REMAPPR_LINK_LINKED; p++) {
		air_run(&a, 1);
		zassert_not_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_SESSION,
				  "a short loss resumes without a handshake");
	}
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	zassert_true(a.link.session.dir[REMAPPR_SESSION_INPUT].tx_counter >= tx_before,
		     "same session: its counters went on, no handshake reset them");

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[2] = 0x01;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro), "the dongle took it");
	air_teardown(&a);
}

/* Past REMAPPR_LINK_FAST_RESUME_US the node re-establishes its session. */
ZTEST(radio_link, test_long_loss_reestablishes_session)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	air_run(&a, 8);
	const uint32_t tx_before =
		a.link.session.dir[REMAPPR_SESSION_INPUT].tx_counter;

	a.beacons_jammed = true;
	air_run(&a, REMAPPR_LINK_FAST_RESUME_US / PERIOD_US + 8U);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_SEARCHING);
	a.beacons_jammed = false;
	run_until_linked(&a, SCAN_PERIODS);
	zassert_true(a.link.session.dir[REMAPPR_SESSION_INPUT].tx_counter < tx_before,
		     "a fresh session started its counters over");
	air_teardown(&a);
}

ZTEST(radio_link, test_session_req_retry)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	struct remappr_link_bond dev_bond = a.dev_bond;
	struct remappr_hub_bond hub_bond = a.hub_bond;

	air_teardown(&a);
	air_init(&a, 0, &dev_bond, &hub_bond, 1, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Eat the first SESSION_REQ — the retry must still link us. */
	a.drop_uplink = true;
	run_until_linked(&a, SCAN_PERIODS);
	air_teardown(&a);
}

ZTEST(radio_link, test_hop_follow)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	/* A failing map channel, then a planned change (CHANGE_CHANNELS) swaps
	 * it out and map_gen bumps; the device must keep hearing beacons (it
	 * follows the map from the beacon) and typing must keep landing. */
	uint8_t victim = a.hub.chanmap.map[0];
	uint8_t gen_before = a.hub.chanmap.map_gen;

	for (int i = 0; i < 64; i++) {
		(void)remappr_hub_channel_result(&a.hub, victim, false);
	}
	zassert_equal(a.hub.chanmap.map_gen, gen_before, "no change on its own");
	zassert_equal(remappr_chanmap_plan_bad(&a.hub.chanmap), 1);
	zassert_true(remappr_chanmap_plan_step(&a.hub.chanmap));
	zassert_true(a.hub.chanmap.map_gen != gen_before);

	air_run(&a, 16); /* let the new map propagate via beacons */
	zassert_equal(a.link.map_gen, a.hub.chanmap.map_gen);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[3] = 0x40;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));
	air_teardown(&a);
}

/* §16 adaptive map, node->dongle wire path: an unACKed uplink the node's PTX
 * observed is forwarded as a REMAPPR_RADIO_REPORT_CHAN_FAIL uplink and lands as
 * a fail sample on the dongle's chanmap (the OK samples come from clean RX in
 * the dongle app; eviction + beacon propagation is test_hop_follow's job). */
ZTEST(radio_link, test_chan_fail_reported_over_air)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t victim = a.hub.chanmap.map[0];

	remappr_link_note_tx_fail(&a.link, victim);
	zassert_equal(a.link.chan_fail_pending, victim,
		      "a linked node must queue the failed channel");
	zassert_equal(a.link.stat_tx_chan_fail, 1,
		      "§20 tx_chan_fail counter tracks the accepted report");

	/* Drain the report — it yields to any keepalive/input owed in the same
	 * slot, so give it a keepalive cycle worth of free owner slots. */
	for (int i = 0; i < 16 && a.link.chan_fail_pending != 0U; i++) {
		air_run(&a, 1);
	}
	zassert_equal(a.link.chan_fail_pending, 0U,
		      "CHAN_FAIL report never drained to an owner slot");
	zassert_equal(a.hub.chanmap.stats[0].fail, 1U,
		      "hub must record exactly one fail on the victim's slot");
	zassert_equal(a.hub.chanmap.stats[0].ok, 0U,
		      "no OK samples fed on this path (RX oks are the app's job)");

	air_teardown(&a);
}

/* Off-link, a missed TX is the ordinary cold-scan deaf window, not RF quality —
 * so note_tx_fail must NOT arm a report (it would name a scan channel). */
ZTEST(radio_link, test_chan_fail_ignored_when_unlinked)
{
	struct air a;

	air_init(&a, 0, NULL, NULL, 0, REMAPPR_RADIO_DEV_KEYBOARD);
	remappr_link_note_tx_fail(&a.link, 40U);
	zassert_equal(a.link.chan_fail_pending, 0U,
		      "must not arm a channel report before LINKED");
	zassert_equal(a.link.stat_tx_chan_fail, 0,
		      "off-link misses must not count as §20 channel fails");
	air_teardown(&a);
}

ZTEST(radio_link, test_consumer_and_system)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	zassert_equal(remappr_link_input_consumer(&a.link, 0x00E9 /* vol+ */),
		      REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_consumer, 0x00E9);
	zassert_true(a.consumer_reports >= 1);

	zassert_equal(remappr_link_input_consumer(&a.link, 0), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_consumer, 0);

	zassert_equal(remappr_link_input_system(&a.link, 0x82 /* sleep */),
		      REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_system, 0x82);

	zassert_equal(remappr_link_input_system(&a.link, 0), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_system, 0);
	air_teardown(&a);
}

ZTEST(radio_link, test_mouse_accumulation)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);

	/* Two sensor frames between slots merge into one radio frame. */
	const struct remappr_radio_mouse m1 = {.buttons = 0x01, .dx = 10,
					       .dy = -3, .wheel = 1};
	const struct remappr_radio_mouse m2 = {.buttons = 0x01, .dx = 5,
					       .dy = -2, .hwheel = -1};

	zassert_equal(remappr_link_input_mouse(&a.link, &m1), REMAPPR_RP_OK);
	zassert_equal(remappr_link_input_mouse(&a.link, &m2), REMAPPR_RP_OK);
	air_run(&a, 2);

	zassert_true(a.mouse_reports >= 1);
	zassert_equal(a.last_mouse.buttons, 0x01);
	zassert_equal(a.last_mouse.dx, 15);
	zassert_equal(a.last_mouse.dy, -5);
	zassert_equal(a.last_mouse.wheel, 1);
	zassert_equal(a.last_mouse.hwheel, -1);
	air_teardown(&a);
}

/* A mouse frame lost on air is re-sent and its motion arrives exactly once,
 * and input queued meanwhile still gets through behind it (the hub would
 * reject it if the counter order broke: capture_hub asserts no error). */
ZTEST(radio_link, test_mouse_resent_after_lost_frame)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	a.ack_uplink = true;
	a.drop_mouse = 1U;

	const struct remappr_radio_mouse m = {.dx = 7, .dy = -2};
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[1] = 0x04;
	zassert_equal(remappr_link_input_mouse(&a.link, &m), REMAPPR_RP_OK);
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 3);

	zassert_equal(a.drop_mouse, 0U, "the first mouse frame was lost");
	zassert_equal(a.mouse_reports, 1U, "the re-send arrived once");
	zassert_equal(a.mouse_dx_sum, 7);
	zassert_equal(a.last_mouse.dy, -2);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro), "kbd state behind it");
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	air_teardown(&a);
}

/* Only the ACK was lost: the dongle has the frame, so the re-send must not
 * add the motion again. */
ZTEST(radio_link, test_mouse_lost_ack_not_doubled)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	a.ack_uplink = true;
	a.lose_mouse_ack = true;

	const struct remappr_radio_mouse m = {.dx = 7};

	zassert_equal(remappr_link_input_mouse(&a.link, &m), REMAPPR_RP_OK);
	air_run(&a, 3);

	zassert_false(a.lose_mouse_ack, "the first ACK was lost");
	zassert_equal(a.mouse_reports, 1U, "the duplicate was dropped");
	zassert_equal(a.mouse_dx_sum, 7);
	air_teardown(&a);
}

/* Every try lost: the frame is given up after REMAPPR_LINK_MOUSE_RETRY_MAX
 * re-sends, and the next motion still flows. */
ZTEST(radio_link, test_mouse_resend_gives_up)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	a.ack_uplink = true;
	a.drop_mouse = 1U + REMAPPR_LINK_MOUSE_RETRY_MAX + 1U; /* one spare */

	const struct remappr_radio_mouse lost = {.dx = 7};
	const struct remappr_radio_mouse next = {.dx = 5};

	zassert_equal(remappr_link_input_mouse(&a.link, &lost), REMAPPR_RP_OK);
	air_run(&a, 3);
	zassert_equal(a.drop_mouse, 1U, "1 send + the re-sends, then nothing");
	a.drop_mouse = 0U;

	zassert_equal(remappr_link_input_mouse(&a.link, &next), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_equal(a.mouse_reports, 1U);
	zassert_equal(a.mouse_dx_sum, 5);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	air_teardown(&a);
}

ZTEST(radio_link, test_rx_garbage_robust)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Truncated/forged frames must neither crash nor change state. */
	static const uint8_t junk1[] = {0x80};
	static const uint8_t junk2[] = {0x06, 0x00, 0xFF};
	static const uint8_t junk3[] = {0x01, 0x00, 0xAA, 0xBB, 0xCC, 0xDD};
	struct remappr_link_out out;

	zassert_true(remappr_link_rx(&a.link, junk1, sizeof(junk1), a.now,
				     &out) < 0);
	(void)remappr_link_rx(&a.link, junk2, sizeof(junk2), a.now, &out);
	(void)remappr_link_rx(&a.link, junk3, sizeof(junk3), a.now, &out);

	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[4] = 0x08;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));
	air_teardown(&a);
}

/* RUCP §6 relay leg, full round-trip across the real hub<->link crypto:
 * the dongle seals an app->node control frame as a CTRL downlink, the link core
 * decrypts it (ACT_CTRL_RX, verbatim 0xE2 frame), the node seals a reply uplink,
 * and the hub decrypts it + correlates it to the pending request. */
ZTEST(radio_link, test_ctrl_relay_roundtrip)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint16_t short_id = 7;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, short_id),
		      REMAPPR_RP_OK);

	/* A plaintext 0xE2 RUCP request addressed to this node's short-id:
	 * [0xE2][UCH: ver|ns|flags|req_id|target(2)|rsvd(2)][inner: cmd|seq|len(2)]. */
	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x11, (uint8_t)short_id, 0x00, 0x00, 0x00,
		0x04, 0x55, 0x00, 0x00,
	};
	struct remappr_hub_out hout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req),
					     &hout),
		      REMAPPR_HUB_ACT_TX, "tx_control sealed a CTRL downlink");
	/* Register the in-flight request so its async reply can be matched
	 * (ns 0x00 = COMMON; opaque to the hub except on a synthetic timeout). */
	zassert_equal(remappr_hub_pending_add(&a.hub, REMAPPR_ORIGIN_USB,
					      short_id, 0x11, 0x00, a.now / 1000U),
		      REMAPPR_RP_OK);

	/* Link decrypts the downlink: the verbatim 0xE2 frame comes out, target
	 * intact (the core does not normalize — that is the main-loop glue's job). */
	struct remappr_link_out lout;
	int lacts = remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);

	zassert_true(lacts & REMAPPR_LINK_ACT_CTRL_RX, "link ACT_CTRL_RX (%d)",
		     lacts);
	zassert_equal(lout.ctrl_len, sizeof(req), "ctrl payload length");
	zassert_mem_equal(lout.ctrl, req, sizeof(req), "ctrl payload bytes");

	/* Node answers: 0xE2 reply, RESP flag set, request_id echoed, its own
	 * short-id stamped. Sealed back as a CTRL uplink. */
	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x11, (uint8_t)short_id, 0x00, 0x00, 0x00,
		0x04, 0x55, 0x00, 0x00,
	};
	struct remappr_link_out lreply;
	int sacts = remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					   &lreply);

	zassert_equal(sacts, REMAPPR_RP_OK, "send_ctrl staged the reply");

	/* The reply is STAGED, not sent: drive periods so the service loop TXes it
	 * in the input-owner slot. A live hub HW-ACKs it, so it goes out once and
	 * the hub decodes it (captured into a.last_ctrl). */
	a.ack_uplink = true;
	uint32_t ctrl_before = a.ctrl_reports;

	for (uint32_t p = 0; p < 8U && a.ctrl_reports == ctrl_before; p++) {
		air_run(&a, 1);
	}
	zassert_true(a.ctrl_reports > ctrl_before,
		     "service TXed the staged reply in-slot; the hub decoded it");
	zassert_equal(a.last_ctrl_len, sizeof(rsp), "reply length round-trips");
	zassert_mem_equal(a.last_ctrl, rsp, sizeof(rsp), "reply bytes round-trip");

	/* Relay counters: one request in, one reply frame staged and ACKed. */
	const uint16_t *st = a.link.stat_relay;

	zassert_equal(st[REMAPPR_RELAY_RX_OK], 1U, "request counted");
	zassert_equal(st[REMAPPR_RELAY_TX_STAGED], 1U, "reply staged counted");
	zassert_equal(st[REMAPPR_RELAY_TX_ACKED], 1U, "reply ACK counted");
	zassert_equal(st[REMAPPR_RELAY_TX_RETRY] + st[REMAPPR_RELAY_TX_GAVE_UP] +
			      st[REMAPPR_RELAY_RX_AUTH] + st[REMAPPR_RELAY_RX_REPLAY],
		      0U, "nothing went wrong");

	uint8_t origin = 0xFF;

	zassert_equal(remappr_hub_match_reply(&a.hub, a.last_ctrl, a.last_ctrl_len,
					      pipe, &origin),
		      REMAPPR_RP_OK, "reply correlated to a pending request");
	zassert_equal(origin, REMAPPR_ORIGIN_USB, "routed to the originator");
	air_teardown(&a);
}

/* A CTRL frame (RX or TX) before a session is up has no key to work with: the
 * link core refuses both paths rather than touching uninitialized crypto. */
ZTEST(radio_link, test_ctrl_rejected_before_link)
{
	struct air a;

	air_init(&a, 0, NULL, NULL, 0, REMAPPR_RADIO_DEV_KEYBOARD);

	/* A well-formed CTRL packet (header + payload + 16-byte MIC) parses, but
	 * the unlinked device has no session to open it under. */
	uint8_t pkt[REMAPPR_RADIO_HDR_LEN + 20U + REMAPPR_RADIO_MIC_CTRL] = {
		REMAPPR_RADIO_REPORT_CTRL, 0,
	};
	struct remappr_link_out out;

	zassert_equal(remappr_link_rx(&a.link, pkt, sizeof(pkt), 0, &out),
		      REMAPPR_RP_EINVAL, "inbound CTRL refused before link");

	uint8_t frame[13] = { 0xE2 };

	zassert_equal(remappr_link_send_ctrl(&a.link, frame, sizeof(frame), 0,
					     &out),
		      REMAPPR_RP_EINVAL, "outbound CTRL refused before link");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_RX_NOT_LINKED], 1U,
		      "inbound refusal counted");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_STAGE_FAIL], 1U,
		      "outbound refusal counted");
	air_teardown(&a);
}

/* Relay counters (relay_stats.h): a request the node drops is counted by why.
 * An exact duplicate is a REPLAY (not abuse); a tampered frame fails its MIC;
 * enough of those in a row trip the §17 limit, which tears the session down —
 * and with it a reply still waiting for its ACK. */
ZTEST(radio_link, test_ctrl_relay_drop_counters)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x11, pipe, 0x00, 0x00, 0x00,
		0x04, 0x55, 0x00, 0x00,
	};
	const uint16_t *st = a.link.stat_relay;
	struct remappr_hub_out hout;
	struct remappr_link_out lout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX, "request delivered");

	/* The same frame again (an ESB retransmit): dropped quietly. */
	zassert_equal(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout),
		      REMAPPR_RP_OK, "duplicate is not an error");
	zassert_equal(st[REMAPPR_RELAY_RX_OK], 1U);
	zassert_equal(st[REMAPPR_RELAY_RX_REPLAY], 1U, "duplicate counted");

	/* A reply waits for its ACK while tampered requests arrive. */
	zassert_equal(remappr_link_send_ctrl(&a.link, req, sizeof(req), a.now,
					     &lout),
		      REMAPPR_RP_OK);
	for (uint32_t i = 0; i < REMAPPR_SESSION_MIC_RUN_MAX; i++) {
		zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req),
						     &hout),
			      REMAPPR_HUB_ACT_TX);
		hout.tx[hout.tx_len - 1U] ^= 0x40U;
		(void)remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);
	}
	zassert_equal(st[REMAPPR_RELAY_RX_AUTH], REMAPPR_SESSION_MIC_RUN_MAX,
		      "each MIC failure counted");
	zassert_equal(a.link.stat_mic_fail, REMAPPR_SESSION_MIC_RUN_MAX,
		      "the §20 lifetime count agrees");
	zassert_equal(st[REMAPPR_RELAY_RX_ABUSE], 1U, "the limit tripped once");
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_SESSION,
		      "session torn down to resume");
	zassert_equal(st[REMAPPR_RELAY_TX_LINK_LOST], 1U,
		      "the waiting reply went with the session");

	/* Until the session is back, a request has nothing to open it. */
	(void)remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);
	zassert_equal(st[REMAPPR_RELAY_RX_NOT_LINKED], 1U, "no-session drop counted");
	zassert_equal(st[REMAPPR_RELAY_RX_OK], 1U, "nothing more delivered");
	air_teardown(&a);
}

/* A relay whose counter ran away must heal (the mouse relay that stayed dead
 * after a USB push until reset). The dongle seals a relayed request when it
 * queues it, so requests the node never hears (dropped by a full downlink
 * queue, or given up after their retries) still use up counter values. Once
 * the node has missed 255 or more in a row it rebuilds the wrong counter from
 * the 8-bit seq. Up to CONFIG_REMAPPR_RADIO_SESSION_RESYNC_BLOCKS extra blocks
 * the next request heals it at once (test_ctrl_relay_resyncs_across_gap); past
 * that every later request fails its MIC while input keeps flowing. A request a
 * second never fills the 10 s abuse window; the run limit drops the session
 * instead, the node resumes, and the relay works again. */
#define RELAY_GAP_BEYOND_RESYNC (256U * (CONFIG_REMAPPR_RADIO_SESSION_RESYNC_BLOCKS + 1U) + 44U)

ZTEST(radio_link, test_ctrl_relay_resyncs_across_gap)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x11, pipe, 0x00, 0x00, 0x00,
		0x04, 0x55, 0x00, 0x00,
	};
	struct remappr_hub_out hout;
	struct remappr_link_out lout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX, "relay works");

	/* 300 requests sealed for the node that it never hears. */
	for (uint32_t i = 0; i < 300U; i++) {
		zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req),
						     &hout),
			      REMAPPR_HUB_ACT_TX);
	}
	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX, "the first request after the gap opens");
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_RX_AUTH], 0U);
	air_teardown(&a);
}

ZTEST(radio_link, test_ctrl_relay_heals_after_counter_gap)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x11, pipe, 0x00, 0x00, 0x00,
		0x04, 0x55, 0x00, 0x00,
	};
	const uint16_t *st = a.link.stat_relay;
	struct remappr_hub_out hout;
	struct remappr_link_out lout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX, "relay works");

	/* More requests sealed for the node than the resync reaches. */
	for (uint32_t i = 0; i < RELAY_GAP_BEYOND_RESYNC; i++) {
		zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req),
						     &hout),
			      REMAPPR_HUB_ACT_TX);
	}

	/* From here on, a request a second: none opens, until the run trips. */
	uint32_t sent = 0;

	while (remappr_link_state_get(&a.link) == REMAPPR_LINK_LINKED &&
	       sent < 2U * REMAPPR_SESSION_MIC_RUN_MAX) {
		air_run(&a, 1000000U / PERIOD_US);
		zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req),
						     &hout),
			      REMAPPR_HUB_ACT_TX);

		int r = remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);

		zassert_false(r > 0 && (r & REMAPPR_LINK_ACT_CTRL_RX) != 0,
			      "a request opened across the gap");
		sent++;
	}
	zassert_equal(sent, REMAPPR_SESSION_MIC_RUN_MAX, "tripped after %u", sent);
	zassert_equal(st[REMAPPR_RELAY_RX_AUTH], REMAPPR_SESSION_MIC_RUN_MAX);
	zassert_equal(st[REMAPPR_RELAY_RX_ABUSE], 1U, "the run limit dropped it");

	/* The node resumes; the dongle seals the next request under the new
	 * session, and it opens. */
	run_until_linked(&a, SCAN_PERIODS);
	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX, "relay works again");
	zassert_equal(st[REMAPPR_RELAY_RX_OK], 2U);
	air_teardown(&a);
}

/* ---- RF link-flap: own-TX deafness vs beacon supervision (§15) -------------- */

/* Drive one period of sustained bonded uplink: a changing key forces a fresh
 * input burst each period (a stand-in for any uplink burst — a control FRAG
 * reply included), so the device flips its radio to PTX and (under the deafness
 * model) misses the next beacon. */
static void drive_uplink_period(struct air *a, uint32_t p)
{
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[1] = (p & 1U) ? 0x10 : 0x20; /* alternate -> a change every period */
	(void)remappr_link_input_kbd(&a->link, nkro);
	air_run(a, 1);
}

/* The dongle drops our session (its §17 abuse limit) while the radio link
 * stays in sync: its radio keeps HW-ACKing our frames but no session takes
 * them. The node must see it in the beacon ACK bits and resume on its own,
 * then input flows again — also when, as on hardware, it misses the beacon
 * right after each of its own uplinks (own-TX deafness). */
ZTEST(radio_link, test_resumes_when_dongle_drops_session)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	a.tx_deaf_model = true;
	a.hub_may_drop = true; /* frames with no session are rejected meanwhile */

	uint8_t pipe = a.dev_bond.link.pipe;

	remappr_session_reset(&a.hub.pipe[pipe].session);
	a.hub.pipe[pipe].session_up = false;

	uint32_t p = 0U;

	for (; p < 120U && !a.hub.pipe[pipe].session_up; p++) {
		if ((p % 3U) == 0U) {
			drive_uplink_period(&a, p); /* sparse, like a keepalive */
		} else {
			air_run(&a, 1);
		}
	}
	zassert_true(a.hub.pipe[pipe].session_up, "node resumed (%u periods)", p);
	zassert_true(p >= REMAPPR_LINK_SESSION_MISS_MAX, "not before the misses");
	/* Detection held under deafness. The model's deafness is total (every
	 * beacon after a TX is lost, the RSP rides one), so lift it to let the
	 * handshake land; a REQ re-send meanwhile gets the same RSP (session.c). */
	a.tx_deaf_model = false;
	run_until_linked(&a, 40U);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

	nkro[3] = 0x08;
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro), "input flows again");
	air_teardown(&a);
}

/* A healthy link never resumes on its own, idle or busy, even while the node
 * misses beacons after its own uplinks (own-TX deafness). */
ZTEST(radio_link, test_session_watch_quiet_when_healthy)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	a.tx_deaf_model = true;

	uint8_t pipe = a.dev_bond.link.pipe;
	uint8_t salt[REMAPPR_PAIR_SALT_LEN];

	memcpy(salt, a.hub.pipe[pipe].session.salt_dev, sizeof(salt));
	for (uint32_t p = 0U; p < 300U; p++) {
		if ((p % 3U) == 0U) {
			drive_uplink_period(&a, p);
		} else {
			air_run(&a, 1);
		}
		zassert_equal(remappr_link_state_get(&a.link),
			      REMAPPR_LINK_LINKED, "period %u", p);
	}
	zassert_mem_equal(a.hub.pipe[pipe].session.salt_dev, salt, sizeof(salt),
			  "no resume on a healthy link");
	air_teardown(&a);
}

/* Without the ACK-liveness refresh, a sustained uplink burst that shadows the
 * beacons (own-TX deafness) starves beacon supervision and flaps the link —
 * the HW symptom that blocks relayed multi-leg control. */
ZTEST(radio_link, test_tx_deafness_flaps_without_ack)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	a.tx_deaf_model = true;
	a.ack_uplink = false; /* model the pre-fix glue: the TX result is discarded */

	bool flapped = false;

	for (uint32_t p = 0; p < 24U; p++) { /* > 128 ms of shadowed beacons */
		drive_uplink_period(&a, p);
		if (remappr_link_state_get(&a.link) != REMAPPR_LINK_LINKED) {
			flapped = true;
		}
	}
	zassert_true(flapped,
		     "own-TX deafness must flap the link without ACK refresh");
	air_teardown(&a);
}

/* With the ACK-liveness refresh (the fix), the very uplinks that shadow the
 * beacons are HW-ACKed by the dongle, holding supervision open: no flap, and
 * input keeps flowing — even though the device hears NO beacons. */
ZTEST(radio_link, test_tx_deafness_held_by_ack)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	a.tx_deaf_model = true;
	a.ack_uplink = true; /* bonded uplinks HW-ACK (REMAPPR_PHY_TX_ACKED) */

	uint32_t frames_before = a.uplink_frames;

	for (uint32_t p = 0; p < 40U; p++) { /* 320 ms, well past beacon-loss */
		drive_uplink_period(&a, p);
		zassert_equal(remappr_link_state_get(&a.link),
			      REMAPPR_LINK_LINKED,
			      "ACK refresh must hold LINKED (period %u)", p);
	}
	zassert_true(a.uplink_frames > frames_before,
		     "input must keep reaching the hub through the deaf window");
	air_teardown(&a);
}

/* Dead-link safety: with the fix ENABLED, a dongle that dies (no beacons AND no
 * ACKs) must still be detected at the unchanged beacon-loss deadline — a device
 * hammering uplinks into the void cannot mask the loss (a dead peer never ACKs,
 * so the refresh never fires). */
ZTEST(radio_link, test_dead_dongle_trips_despite_tx)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	a.tx_deaf_model = true;
	a.ack_uplink = true;     /* fix on ... */
	a.beacons_jammed = true; /* ... but the dongle is gone: it cannot ACK */

	uint32_t tripped_at = 0;

	for (uint32_t p = 0; p < 20U; p++) {
		drive_uplink_period(&a, p);
		if (tripped_at == 0U &&
		    remappr_link_state_get(&a.link) != REMAPPR_LINK_LINKED) {
			tripped_at = p + 1U;
		}
	}
	zassert_true(tripped_at != 0U,
		     "dead dongle must trip even while the device transmits");
	/* beacon_loss_us = 128 ms = 16 periods; allow a little scheduling slop. */
	zassert_true(tripped_at <= 18U,
		     "dead-link detection deadline blew out (%u periods)",
		     tripped_at);
	air_teardown(&a);
}

/* ---- §6 relay reply leg vs the own-TX-deafness flap ------------------------- */

/* The HW symptom that blocked sealed relay round-trips: an off-slot CTRL reply
 * deafens the device to the beacon without being heard, starving supervision
 * until the link flaps. The fix STAGES the reply and TXes it IN the input-owner
 * slot, where the dongle is listening and HW-ACKs it — that ACK holds beacon
 * supervision, so a device answering a relayed request never flaps even though
 * its own TX deafens it to every beacon. native_sim stand-in for the bench. */
ZTEST(radio_link, test_ctrl_reply_inslot_no_flap)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, 7), REMAPPR_RP_OK);

	/* The node stages a sealed reply to a relayed request. */
	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x22, 7, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out lreply;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					     &lreply),
		      REMAPPR_RP_OK, "reply staged");

	a.tx_deaf_model = true; /* every uplink deafens the device to the next beacon */
	a.ack_uplink = true;    /* ... but in-slot uplinks are HW-ACKed */

	/* Sustained input shadows EVERY beacon for > 128 ms (the flap window). The
	 * staged reply must still go out in-slot and be ACKed, and the link must
	 * ride the whole burst LINKED — the symptom the off-slot reply caused. */
	for (uint32_t p = 0; p < 24U; p++) {
		uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};

		nkro[1] = (p & 1U) ? 0x10 : 0x20; /* change each period -> an uplink */
		(void)remappr_link_input_kbd(&a.link, nkro);
		air_run(&a, 1);
		zassert_equal(remappr_link_state_get(&a.link),
			      REMAPPR_LINK_LINKED,
			      "reply + sustained uplink must hold LINKED (period %u)", p);
	}
	zassert_true(a.ctrl_reports > 0U, "the reply reached the hub");
	zassert_equal(a.last_ctrl_len, sizeof(rsp), "reply length round-trips");
	zassert_mem_equal(a.last_ctrl, rsp, sizeof(rsp), "reply bytes round-trip");
	air_teardown(&a);
}

/* A reply whose first in-slot TX is lost (no ACK) is re-sent at the retry
 * cadence and still lands — without flapping, because the device hears beacons
 * in the quiet periods between attempts. (Re-sending the identical sealed bytes
 * is safe: a duplicate the dongle already holds is replay-dropped, benign.) */
ZTEST(radio_link, test_ctrl_reply_retries_when_dropped)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, 7), REMAPPR_RP_OK);

	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x33, 7, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out lreply;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					     &lreply),
		      REMAPPR_RP_OK, "reply staged");

	a.tx_deaf_model = true;
	a.ack_uplink = true;
	a.drop_uplink = true; /* eat the FIRST reply TX -> no ACK -> must retry */

	for (uint32_t p = 0; p < 24U && a.ctrl_reports == 0U; p++) {
		air_run(&a, 1);
		zassert_equal(remappr_link_state_get(&a.link),
			      REMAPPR_LINK_LINKED,
			      "retry must not flap the link (period %u)", p);
	}
	zassert_true(a.ctrl_reports > 0U,
		     "the retried reply eventually reached the hub");
	zassert_equal(a.last_ctrl_len, sizeof(rsp), "retried reply length");
	zassert_mem_equal(a.last_ctrl, rsp, sizeof(rsp), "retried reply bytes");
	zassert_true(a.link.stat_relay[REMAPPR_RELAY_TX_RETRY] >= 1U,
		     "the re-send counted");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_ACKED], 1U,
		      "the retried reply's ACK counted");
	air_teardown(&a);
}

/* A held key must not drop on the host while a §6 relay reply is retried on a
 * lossy link. The reply gates input until it ACKs, and a failed reply TX used to
 * wait RETRY_PERIODS before its re-send, so a few lost reply TXs left the node
 * silent past the dongle failsafe (100 ms): the host saw the key released
 * mid-hold, and a press + release in that window collapsed into the release.
 * Bench: a sticky Shift released for 8-83 ms under relay load (2026-11-15). */
ZTEST(radio_link, test_held_key_survives_lost_ctrl_reply)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;

	uint8_t pipe = a.dev_bond.link.pipe;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, 7), REMAPPR_RP_OK);

	const uint8_t held[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0x10}; /* 0x04 down */

	zassert_equal(remappr_link_input_kbd(&a.link, held), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_kbd[1], 0x10, "key held on the host");
	a.kbd_all_up = 0U;

	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x66, 7, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out lreply;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					     &lreply),
		      REMAPPR_RP_OK, "reply staged");
	a.drop_ctrl = 3U; /* three reply TXs lost on the air */

	for (uint32_t p = 0; p < 60U; p++) {
		air_run(&a, 1);
		zassert_equal(a.kbd_all_up, 0U,
			      "host saw the held key released (period %u)", p);
	}
	zassert_equal(a.last_kbd[1], 0x10, "key still held on the host");
	zassert_true(a.ctrl_reports > 0U, "the reply still got through");
	zassert_mem_equal(a.last_ctrl, rsp, sizeof(rsp), "reply bytes");
	air_teardown(&a);
}

/* A tap that lands while a §6 relay reply is being retried still reaches the
 * host as a press then a release (bench, 2026-11-15: short taps lost under
 * relay load on a poor link). */
ZTEST(radio_link, test_tap_survives_ctrl_reply_retries)
{
	static const uint8_t press[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0x10};
	static const uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	zassert_equal(remappr_hub_set_short_id(&a.hub, a.dev_bond.link.pipe, 7),
		      REMAPPR_RP_OK);

	uint32_t base = kbd_settle(&a);
	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x67, 7, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out lreply;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					     &lreply),
		      REMAPPR_RP_OK, "reply staged");
	a.drop_ctrl = 6U;
	zassert_equal(remappr_link_input_kbd(&a.link, press), REMAPPR_RP_OK);
	air_run(&a, 7); /* a 56 ms tap */
	zassert_equal(remappr_link_input_kbd(&a.link, up), REMAPPR_RP_OK);
	air_run(&a, 24);

	zassert_true(a.kbd_reports >= base + 2U, "press and release reported (%u)",
		     a.kbd_reports - base);
	zassert_equal(a.kbd_log[base][1], 0x10, "the press reached the host");
	zassert_equal(a.kbd_log[base + 1U][1], 0x00, "then the release");
	zassert_true(a.ctrl_reports > 0U, "the reply got through");
	air_teardown(&a);
}

/* A tap whose press loses every one of its k sends on the air still reaches
 * the host: the release queued behind it must wait until the press is
 * delivered. It used to take over once the press had used its k sends, ACKed
 * or not, so the tap vanished (bench, 2026-11-15: lost taps under relay load on
 * a poor link, one per never-ACKed state replaced). */
ZTEST(radio_link, test_tap_survives_lost_press_sends)
{
	static const uint8_t press[REMAPPR_RADIO_KBD_PAYLOAD] = {0, 0x10};
	static const uint8_t up[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;

	uint32_t base = kbd_settle(&a);

	a.drop_kbd = REMAPPR_RADIO_KBD_REPEATS_DEFAULT + 1U; /* every press send */
	zassert_equal(remappr_link_input_kbd(&a.link, press), REMAPPR_RP_OK);
	air_run(&a, 1);
	zassert_equal(remappr_link_input_kbd(&a.link, up), REMAPPR_RP_OK);
	air_run(&a, 16);

	zassert_true(a.kbd_reports >= base + 2U, "press and release reported (%u)",
		     a.kbd_reports - base);
	zassert_equal(a.kbd_log[base][1], 0x10, "the press reached the host");
	zassert_equal(a.kbd_log[base + 1U][1], 0x00, "then the release");
	air_teardown(&a);
}

/* The slot-discipline guard the air ACK model alone cannot see (it ACKs any
 * uplink): a staged reply must be held until the input-owner slot and TXed ONLY
 * there — exactly where the dongle is listening on real hardware. Stepping a
 * whole period tick-by-tick, any reply TX that lands on a non-KEYBOARD tick
 * (the off-slot send that flapped the link) fails this. */
ZTEST(radio_link, test_ctrl_reply_waits_for_owner_slot)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x44, 0, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out out;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					     &out),
		      REMAPPR_RP_OK, "reply staged, no immediate TX");

	bool sent = false;

	for (uint32_t t = 0; t < grid.ticks && !sent; t++) {
		uint32_t now = a.now + t * grid.tick_us;
		struct remappr_link_out lout;
		int acts = remappr_link_service(&a.link, now, &lout);

		if (acts & REMAPPR_LINK_ACT_TX) {
			uint8_t tick = (uint8_t)(((now + a.link.epoch_offset) /
						  grid.tick_us) % grid.ticks);

			zassert_equal(remappr_tdma_owner_of(&grid, tick),
				      REMAPPR_TDMA_KEYBOARD,
				      "reply TXed off-slot at tick %u", tick);
			sent = true;
		}
	}
	zassert_true(sent, "the staged reply went out within one period");
	air_teardown(&a);
}

/* A staged reply is sealed under the live session and must never be re-sent
 * under a re-keyed session the dongle cannot open (that would burn its §17 abuse
 * budget). While the reply is in flight the beacon-loss flap is HELD OFF (so a
 * lossy control burst gets its full retry window instead of flapping the link
 * out from under the reply) — but that hold is BOUNDED by the CTRL_RETRY_MAX abandon:
 * once the reply is given up the link is free to trip. Here the dongle goes
 * fully silent (no beacons, no ACKs): the link rides LINKED through the retry
 * window, then — reply abandoned — supervision trips and the reply is gone,
 * never carried into the re-keyed session. */
ZTEST(radio_link, test_ctrl_reply_dropped_on_link_loss)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Pin an explicit 256 ms grace (see the production default's rationale):
	 * otherwise the ~1.5 s flap-hold outlasts this test's retry-abandon window. */
	a.link.cfg.ctrl_grace_us = 256000U;

	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x55, 0, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out out;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now,
					     &out),
		      REMAPPR_RP_OK, "reply staged");
	zassert_true(a.link.ctrl_pend_len > 0U, "reply is pending");

	/* Dongle goes silent: no beacons, no ACKs. */
	a.beacons_jammed = true;

	/* Well past the bare beacon-loss deadline (16 periods) the link is STILL
	 * up: the in-flight reply holds supervision off so it keeps its retry
	 * window (the pre-fix behavior would already have flapped and dropped it). */
	air_run(&a, 20);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
		      "an in-flight reply must hold the link through its retry window");
	zassert_true(a.link.ctrl_pend_len > 0U, "reply still pending during the hold");

	/* But the hold is bounded by the CTRL_RETRY_MAX abandon: the reply is
	 * re-sent every retry_periods, and after CTRL_RETRY_MAX resends it is given
	 * up; the grace (refreshed by each resend) then lapses and supervision is
	 * free to trip. It must, and the reply must be gone. Budget the wait from
	 * those constants so it tracks CTRL_RETRY_MAX instead of a stale magic count
	 * (9 resend windows + the 32-period grace + slop). */
	uint32_t tripped_after = 0;
	const uint32_t trip_budget =
		(REMAPPR_LINK_CTRL_RETRY_MAX + 1U) * a.link.cfg.retry_periods +
		a.link.cfg.ctrl_grace_us / PERIOD_US + 16U;

	for (uint32_t p = 1; p <= trip_budget; p++) {
		air_run(&a, 1);
		if (remappr_link_state_get(&a.link) != REMAPPR_LINK_LINKED) {
			tripped_after = p;
			break;
		}
	}
	zassert_true(tripped_after != 0U,
		     "supervision must trip once the abandoned reply stops holding it");
	zassert_equal(a.link.ctrl_pend_len, 0U,
		      "the staged reply must be dropped, never re-sent under a re-key");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_RETRY],
		      REMAPPR_LINK_CTRL_RETRY_MAX, "every re-send counted");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_GAVE_UP], 1U,
		      "the abandon counted");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_LINK_LOST], 0U,
		      "already abandoned when the link dropped");
	air_teardown(&a);
}

/* §6 relay is synchronous request/response through ONE ctrl_pend slot. If a
 * reply's HW-ACK is lost on a flaky link, the node keeps retrying it — and the
 * NEXT request's reply must not be head-of-line-blocked behind that stale reply
 * (remappr_link_send_ctrl refuses a second reply while one is in flight). A
 * fresh authenticated inbound request retires the in-flight reply so THIS
 * request's reply can stage. This was the HW-proven root cause of the sealed
 * §6.3 relay verb (WBEGIN) deterministically timing out (ERR_STATE): its reply
 * was generated fine but blocked behind the prior handshake reply whose ACK the
 * lossy bench had dropped. */
ZTEST(radio_link, test_new_request_supersedes_stale_ctrl_reply)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint16_t short_id = 7;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, short_id),
		      REMAPPR_RP_OK);

	/* Reply #1 staged, TXed once, but its ACK is eaten -> left in flight. */
	const uint8_t rsp1[] = {
		0xE2, 2, 0x00, 0x80, 0x11, (uint8_t)short_id, 0, 0, 0, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out o;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp1, sizeof(rsp1), a.now, &o),
		      REMAPPR_RP_OK, "reply #1 staged");

	a.tx_deaf_model = true;
	a.ack_uplink = true;
	a.drop_uplink = true; /* eat reply #1's first TX -> no ACK -> stays in flight */
	air_run(&a, 1);
	zassert_true(a.link.ctrl_pend_len > 0U,
		     "reply #1 is still in flight (unACKed, awaiting retry)");

	/* A NEW request #2 arrives for this node while reply #1 is still pending. */
	const uint8_t req2[] = {
		0xE2, 2, 0x00, 0x00, 0x22, (uint8_t)short_id, 0, 0, 0, 0x04, 0x66, 0, 0,
	};
	struct remappr_hub_out hout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req2, sizeof(req2), &hout),
		      REMAPPR_HUB_ACT_TX, "dongle sealed request #2");

	struct remappr_link_out lout;
	int lacts = remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);

	zassert_true(lacts & REMAPPR_LINK_ACT_CTRL_RX, "request #2 delivered (%d)",
		     lacts);
	zassert_equal(a.link.ctrl_pend_len, 0U,
		      "the fresh request #2 retires the stale in-flight reply #1");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_SUPERSEDED], 1U,
		      "the retired reply counted");

	/* Reply #2 now stages cleanly instead of being refused as "a reply in flight". */
	const uint8_t rsp2[] = {
		0xE2, 2, 0x00, 0x80, 0x22, (uint8_t)short_id, 0, 0, 0, 0x04, 0x66, 0, 0,
	};
	zassert_equal(remappr_link_send_ctrl(&a.link, rsp2, sizeof(rsp2), a.now, &lout),
		      REMAPPR_RP_OK,
		      "reply #2 stages — not head-of-line-blocked behind the stale reply");
	air_teardown(&a);
}

/* The ESB peer's node-bus pipe (0xE3, docs/plans/universal-device-model.md §8.4) is
 * full-duplex: a coordinator heartbeat arriving while the member's chunk is
 * still in flight must not retire that chunk. Only a 0xE2 request supersedes. */
ZTEST(radio_link, test_peer_pipe_downlink_keeps_staged_uplink)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint8_t up[] = {0xE3, 0x05, 0x11, 0x22, 0x33, 0x44, 0x00};
	struct remappr_link_out o;

	zassert_equal(remappr_link_send_ctrl(&a.link, up, sizeof(up), a.now, &o),
		      REMAPPR_RP_OK, "chunk staged");

	const uint8_t down[] = {0xE3, 0x03, 0x66, 0x77, 0x00};
	struct remappr_hub_out hout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, down, sizeof(down), &hout),
		      REMAPPR_HUB_ACT_TX);

	struct remappr_link_out lout;
	int lacts = remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);

	zassert_true(lacts & REMAPPR_LINK_ACT_CTRL_RX, "chunk delivered (%d)", lacts);
	zassert_mem_equal(lout.ctrl, down, sizeof(down));
	zassert_true(a.link.ctrl_pend_len > 0U, "the staged uplink chunk survives");
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_SUPERSEDED], 0U);
	air_teardown(&a);
}

/* A relayed reply too large for one on-air frame is staged as a §9.2 FRAG chain:
 * remappr_link_send_ctrl seals the FIRST fragment into the in-flight ctrl_pend
 * head and APPENDS the rest into the ctrl_q ring, which the service loop streams
 * one-per-owner-slot, promoting the next as each ACKs. All N fragments must reach
 * the hub IN ORDER in a single burst — the win that turns an N-round-trip
 * GET_KEY_LAYOUT (each round-trip a full app->dongle->node->dongle->app leg) into
 * one node-driven burst, so a behind-dongle read is as fast as direct USB. */
ZTEST(radio_link, test_ctrl_reply_frag_chain_streams_in_order)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, 7), REMAPPR_RP_OK);

	a.tx_deaf_model = true; /* realistic: every reply TX deafens the next beacon */
	a.ack_uplink = true;    /* in-slot uplinks are HW-ACKed -> promote the next */

	/* Stage a 5-fragment chain (a ~15-key layout fragments into ~5 frames). Each
	 * fragment is a distinct 0xE2 frame; the link core treats the payload as
	 * opaque, so a marker byte suffices to prove order. */
	enum { NFRAG = 5 };

	for (uint8_t i = 0; i < NFRAG; i++) {
		const uint8_t frag[13] = {
			0xE2, 2, 0x00, 0x80, 0x60, 7, 0, 0, 0, 0x43, i, 0, 0,
		};
		struct remappr_link_out o;

		zassert_equal(remappr_link_send_ctrl(&a.link, frag, sizeof(frag),
						     a.now, &o),
			      REMAPPR_RP_OK, "fragment %u staged", i);
	}
	zassert_equal(a.link.ctrl_q_count, NFRAG - 1,
		      "head holds frag 0; the ring holds the other %d", NFRAG - 1);

	/* Drain: the whole chain must stream out (and hold LINKED) within a few
	 * periods — several owner slots per period, one fragment each. */
	for (uint32_t p = 0; p < 24U && a.ctrl_reports < NFRAG; p++) {
		air_run(&a, 1);
		zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
			      "the FRAG burst must hold LINKED (period %u)", p);
	}

	zassert_equal(a.ctrl_reports, (uint32_t)NFRAG,
		      "all %d fragments reached the hub", NFRAG);
	zassert_equal(a.link.ctrl_pend_len, 0U, "chain fully drained (head empty)");
	zassert_equal(a.link.ctrl_q_count, 0U, "ring empty");

	/* Every fragment arrived, in the order it was staged. */
	for (uint8_t i = 0; i < NFRAG; i++) {
		zassert_equal(a.ctrl_log_len[i], 13U, "fragment %u length", i);
		zassert_equal(a.ctrl_log[i][10], i,
			      "fragment %u arrived out of order", i);
	}
	air_teardown(&a);
}

/* A received CTRL downlink is proof the dongle is alive on-channel NOW, so it
 * must refresh beacon supervision just like an ACKed uplink (remappr_link_tx_acked)
 * does. Otherwise a control burst — during which the node is deaf to beacons in
 * its own TX windows, and replies may go unACKed on a lossy link — trips
 * beacon-loss and flaps the link out of LINKED mid-exchange, refusing to stage
 * the reply (the sealed §6.3 relay verb's ERR_STATE, second failure mode behind
 * the head-of-line block). Here beacons are jammed the whole time; only the
 * relayed downlinks keep the link alive well past beacon_loss. */
ZTEST(radio_link, test_ctrl_downlink_holds_supervision)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.dev_bond.link.pipe;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, 7), REMAPPR_RP_OK);

	a.beacons_jammed = true; /* deaf to beacons, as during an own-TX burst */

	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x11, 7, 0, 0, 0, 0x04, 0x55, 0, 0,
	};

	/* 40 periods is 2.5x beacon_loss (16 periods): without the downlink refresh
	 * supervision would have tripped long ago. */
	for (uint32_t p = 0; p < 40U; p++) {
		struct remappr_hub_out hout;

		zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req),
						     &hout),
			      REMAPPR_HUB_ACT_TX);

		struct remappr_link_out lout;

		zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now,
					     &lout) & REMAPPR_LINK_ACT_CTRL_RX,
			     "downlink delivered (period %u)", p);
		air_run(&a, 1);
		zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
			      "downlink RX must hold supervision (period %u)", p);
	}
	air_teardown(&a);
}

/* The control-grace window: a SINGLE decrypted downlink holds beacon supervision
 * for cfg.ctrl_grace_us — PAST the bare beacon-loss deadline — even with no reply
 * staged and no further downlink. This is the fix for the sealed §6.3 relay verb
 * (WBEGIN) failing on HW: the node receives the request, but the link flaps in
 * the request->process->stage gap (the node is beacon-deaf across its own reply
 * burst), so send_ctrl hits !LINKED and the reply never stages. The ctrl_pend
 * hold cannot cover this — ctrl_pend_len is still 0 during that gap. The grace
 * does. It stays BOUNDED: once it lapses with the dongle still silent, beacon
 * loss trips as normal (dual-instrumented HW root-cause, 2026-07-01). */
ZTEST(radio_link, test_ctrl_grace_holds_then_trips)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	/* Pin an explicit 256 ms (32-period) grace: the production default is sized to
	 * outlast a config-slot flash erase (~1.5 s), far beyond this test's period
	 * budget. This test exercises the hold-then-trip logic, not that tuning. */
	a.link.cfg.ctrl_grace_us = 256000U;

	uint8_t pipe = a.dev_bond.link.pipe;

	zassert_equal(remappr_hub_set_short_id(&a.hub, pipe, 7), REMAPPR_RP_OK);

	/* One relayed request arrives (opens the grace), then the dongle goes silent
	 * — no reply is staged, mirroring the FINISH->WBEGIN gap on HW. */
	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x11, 7, 0, 0, 0, 0x04, 0x55, 0, 0,
	};
	struct remappr_hub_out hout;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);

	struct remappr_link_out lout;

	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
			     REMAPPR_LINK_ACT_CTRL_RX,
		     "the downlink request is delivered");
	zassert_equal(a.link.ctrl_pend_len, 0U,
		      "no reply staged — the grace, not the ctrl_pend hold, must carry this");

	a.beacons_jammed = true; /* dongle goes silent right after the request */

	/* Past the bare beacon-loss deadline (16 periods) but within the grace
	 * (256 ms = 32 periods) the link is HELD — pre-fix it flapped at 16 and a
	 * reply staged in this window would have been refused (the HW ERR_STATE). */
	air_run(&a, 20);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
		      "one downlink must hold supervision through the control-grace window");

	/* Bounded: with the dongle still silent past the grace, beacon-loss trips. */
	uint32_t tripped_after = 0;

	for (uint32_t p = 1; p <= 30U; p++) {
		air_run(&a, 1);
		if (remappr_link_state_get(&a.link) != REMAPPR_LINK_LINKED) {
			tripped_after = p;
			break;
		}
	}
	zassert_true(tripped_after != 0U,
		     "the grace must lapse and beacon-loss must still trip a dead dongle");
	air_teardown(&a);
}

/* §5 live role, node->dongle wire path: a node-bus election promoted this node,
 * remappr_link_set_role queues a REPORT_ROLE uplink, and the dongle's roster
 * entry (hub pipe node_role — what GET_MASTER/LIST_NODES serve) tracks it
 * without a re-pair. */
ZTEST(radio_link, test_role_reported_over_air)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.link.bond.link.pipe;
	uint8_t role = 0x12U; /* CLUSTER_MAIN | USB_OUTPUT */

	remappr_link_set_role(&a.link, role);
	zassert_equal(a.link.role_pending, role,
		      "a role change must queue a REPORT_ROLE uplink");
	zassert_equal(a.link.cfg.node_role, role,
		      "cfg.node_role must track the live role (re-pair seed)");

	/* Drain — it yields to any keepalive/input owed in the same slot. */
	for (int i = 0; i < 16 && a.link.role_pending != 0U; i++) {
		air_run(&a, 1);
	}
	zassert_equal(a.link.role_pending, 0U,
		      "ROLE report never drained to an owner slot");
	zassert_equal(a.hub.pipe[pipe].node_role, role,
		      "the dongle roster must track the live role");

	/* Idempotent: re-setting the same role queues nothing new. */
	remappr_link_set_role(&a.link, role);
	zassert_equal(a.link.role_pending, 0U,
		      "same role twice must not re-arm the report");

	/* Role 0 (IDLE) is meaningless on the wire — ignored. */
	remappr_link_set_role(&a.link, 0U);
	zassert_equal(a.link.role_pending, 0U);
	zassert_equal(a.link.cfg.node_role, role);

	air_teardown(&a);
}

/* REPORT_ROLE is cleared when emitted, ACKed or not, so every session resume
 * re-sends the current role: a lost report (or a dongle that forgot) is
 * repaired without waiting for the next role change (radio_proto.h contract). */
ZTEST(radio_link, test_role_resent_on_resume)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.link.bond.link.pipe;
	uint8_t role = 0x12U; /* CLUSTER_MAIN | USB_OUTPUT */

	remappr_link_set_role(&a.link, role);
	for (int i = 0; i < 16 && a.link.role_pending != 0U; i++) {
		air_run(&a, 1);
	}
	zassert_equal(a.hub.pipe[pipe].node_role, role);

	a.hub.pipe[pipe].node_role = 0U; /* the report was lost / dongle forgot */

	a.beacons_jammed = true;
	air_run(&a, 32);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_SEARCHING);
	a.beacons_jammed = false;
	run_until_linked(&a, SCAN_PERIODS);

	for (int i = 0; i < 16 && a.link.role_pending != 0U; i++) {
		air_run(&a, 1);
	}
	zassert_equal(a.hub.pipe[pipe].node_role, role,
		      "a resume must re-send the live role");
	air_teardown(&a);
}

/* §5.9 battery, node->dongle wire path: only the node can read its own charge,
 * so REPORT_BATTERY is the dongle directory's sole source — before it,
 * LIST_NODES/GET_NODE_INFO reported 0 for every node forever. */
ZTEST(radio_link, test_battery_reported_over_air)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);

	uint8_t pipe = a.link.bond.link.pipe;

	zassert_equal(a.hub.pipe[pipe].battery_soc, REMAPPR_BATTERY_SOC_UNKNOWN,
		      "a fresh bond seeds UNKNOWN (0xFF), which is NOT 0 = 0%%");

	remappr_link_set_battery(&a.link, 76U, 0U);
	zassert_true(a.link.battery_pending, "a charge must queue an uplink");

	for (int i = 0; i < 16 && a.link.battery_pending; i++) {
		air_run(&a, 1);
	}
	zassert_false(a.link.battery_pending,
		      "BATTERY report never drained to an owner slot");
	zassert_equal(a.hub.pipe[pipe].battery_soc, 76U,
		      "the dongle directory must carry the reported charge");

	/* 0% is a real charge level, not "nothing pending" — it must reach the
	 * dongle like any other value (the reason the pending flag is separate
	 * from the value, unlike role/chan_fail). */
	remappr_link_set_battery(&a.link, 0U, 0U);
	zassert_true(a.link.battery_pending, "0%% is a legitimate charge to report");
	for (int i = 0; i < 16 && a.link.battery_pending; i++) {
		air_run(&a, 1);
	}
	zassert_equal(a.hub.pipe[pipe].battery_soc, 0U, "0%% must reach the directory");

	/* Full-state refresh: re-reporting an unchanged charge RE-ARMS, so a
	 * periodic caller repairs a dongle that restarted and forgot. */
	remappr_link_set_battery(&a.link, 0U, 0U);
	zassert_true(a.link.battery_pending,
		     "an unchanged charge must still re-arm (dongle-restart repair)");
	/* ...but the same value already queued is not queued twice. */
	a.link.battery_soc = 55U;
	remappr_link_set_battery(&a.link, 55U, 0U);
	zassert_true(a.link.battery_pending);

	/* A bad sensor read never reaches the wire; UNKNOWN is allowed through. */
	remappr_link_set_battery(&a.link, 101U, 0U);
	zassert_equal(a.link.battery_soc, 55U, "an out-of-range charge must be rejected");
	remappr_link_set_battery(&a.link, REMAPPR_BATTERY_SOC_UNKNOWN, 0U);
	zassert_equal(a.link.battery_soc, REMAPPR_BATTERY_SOC_UNKNOWN,
		      "the UNKNOWN sentinel is a legal report");

	/* Charging travels in the flags byte and lands in the directory. */
	remappr_link_set_battery(&a.link, 64U, REMAPPR_BATTERY_FLAG_CHARGING);
	for (int i = 0; i < 16 && a.link.battery_pending; i++) {
		air_run(&a, 1);
	}
	zassert_false(a.link.battery_pending);
	zassert_equal(a.hub.pipe[pipe].battery_soc, 64U);
	zassert_equal(a.hub.pipe[pipe].battery_flags, REMAPPR_BATTERY_FLAG_CHARGING,
		      "the charging flag must reach the dongle");

	air_teardown(&a);
}

/* ---- gamepad (input-layout plan §7) ------------------------------------------- */

/* A gamepad state @p x off neutral on the X axis (LE i16 at bytes 5-6). */
static void pad_with_x(uint8_t out[REMAPPR_RADIO_GAMEPAD_PAYLOAD], int16_t x)
{
	static const uint8_t neutral[] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	memcpy(out, neutral, sizeof(neutral));
	out[5] = (uint8_t)((uint16_t)x & 0xFFU);
	out[6] = (uint8_t)((uint16_t)x >> 8);
}

/* An ACKed state is sent once; the same state again sends nothing. */
ZTEST(radio_link, test_gamepad_state_sent_once_when_acked)
{
	struct air a;
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];

	pair_to_linked(&a, REMAPPR_RADIO_DEV_JOYSTICK);
	a.ack_uplink = true;

	pad_with_x(pad, 1234);
	zassert_equal(remappr_link_input_gamepad(&a.link, pad), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.gamepad_reports, 1U);
	zassert_mem_equal(a.last_gamepad, pad, sizeof(pad));

	zassert_equal(remappr_link_input_gamepad(&a.link, pad), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.gamepad_reports, 1U, "an unchanged state is not re-sent");
	air_teardown(&a);
}

/* A lost frame is re-sent with the NEWEST state: a state that changed while
 * the first was on the air wins, and the hub accepts the fresh seal. */
ZTEST(radio_link, test_gamepad_lost_frame_resends_newest)
{
	struct air a;
	uint8_t first[REMAPPR_RADIO_GAMEPAD_PAYLOAD];
	uint8_t newest[REMAPPR_RADIO_GAMEPAD_PAYLOAD];

	pair_to_linked(&a, REMAPPR_RADIO_DEV_JOYSTICK);
	a.ack_uplink = true;
	a.drop_gamepad = UINT8_MAX; /* every try of `first` is lost */

	pad_with_x(first, 1000);
	pad_with_x(newest, -2000);
	zassert_equal(remappr_link_input_gamepad(&a.link, first), REMAPPR_RP_OK);
	air_run(&a, 1);
	zassert_true(a.drop_gamepad < UINT8_MAX, "`first` went on the air");
	zassert_equal(remappr_link_input_gamepad(&a.link, newest), REMAPPR_RP_OK);
	a.drop_gamepad = 0U;
	air_run(&a, 4);

	zassert_equal(a.gamepad_reports, 1U, "only the newest state arrived");
	zassert_mem_equal(a.last_gamepad, newest, sizeof(newest));
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	air_teardown(&a);
}

/* Only the ACK was lost: the state is sent again (full state, so the repeat
 * is harmless) and stops once one is ACKed. */
ZTEST(radio_link, test_gamepad_lost_ack_resent_until_acked)
{
	struct air a;
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];

	pair_to_linked(&a, REMAPPR_RADIO_DEV_JOYSTICK);
	a.ack_uplink = true;
	a.lose_gamepad_ack = true;

	pad_with_x(pad, 77);
	zassert_equal(remappr_link_input_gamepad(&a.link, pad), REMAPPR_RP_OK);
	air_run(&a, 4);

	zassert_false(a.lose_gamepad_ack, "the first ACK was lost");
	zassert_equal(a.gamepad_reports, 2U, "re-sent once, then ACKed");
	zassert_mem_equal(a.last_gamepad, pad, sizeof(pad));
	air_teardown(&a);
}

/* Unlike the mouse, a gamepad state is never given up while linked: a stick
 * let go must not stay deflected on the host. */
ZTEST(radio_link, test_gamepad_never_gives_up)
{
	struct air a;
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];

	pair_to_linked(&a, REMAPPR_RADIO_DEV_JOYSTICK);
	a.ack_uplink = true;
	a.drop_gamepad = REMAPPR_LINK_MOUSE_RETRY_MAX + 3U;

	pad_with_x(pad, -1);
	zassert_equal(remappr_link_input_gamepad(&a.link, pad), REMAPPR_RP_OK);
	air_run(&a, 12);

	zassert_equal(a.drop_gamepad, 0U);
	zassert_equal(a.gamepad_reports, 1U, "it got through in the end");
	zassert_mem_equal(a.last_gamepad, pad, sizeof(pad));
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	air_teardown(&a);
}

/* After the link drops (the dongle put the pad back to neutral) and comes
 * back, the node sends its state again without waiting for a change. */
ZTEST(radio_link, test_gamepad_state_resent_after_relink)
{
	struct air a;
	static const uint8_t neutral[] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD];

	pair_to_linked(&a, REMAPPR_RADIO_DEV_JOYSTICK);
	a.ack_uplink = true;

	pad_with_x(pad, 32767);
	zassert_equal(remappr_link_input_gamepad(&a.link, pad), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_mem_equal(a.last_gamepad, pad, sizeof(pad));

	a.beacons_jammed = true;
	air_run(&a, 40);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_SEARCHING);
	zassert_mem_equal(a.last_gamepad, neutral, sizeof(neutral),
			  "the hub failsafe put it back to neutral");

	a.beacons_jammed = false;
	run_until_linked(&a, SCAN_PERIODS);
	air_run(&a, 2);
	zassert_mem_equal(a.last_gamepad, pad, sizeof(pad), "state restored");
	air_teardown(&a);
}

/* A joystick that never moved does not send a state on relink (a zeroed
 * buffer would read as hat UP). */
ZTEST(radio_link, test_gamepad_quiet_until_first_input)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_JOYSTICK);
	a.ack_uplink = true;
	air_run(&a, 4);
	zassert_equal(a.gamepad_reports, 0U);
	air_teardown(&a);
}

/* ---- remembered channels ------------------------------------------------------ */

ZTEST(radio_link, test_chanmem_codec)
{
	struct remappr_link_chanmem mem = {
		.map_gen = 9, .map_count = 8,
		.map = {2, 8, 14, 20, 26, 32, 38, 44},
		.known_count = 3, .known = {2, 50, 100},
	};
	struct remappr_link_chanmem back;
	uint8_t buf[REMAPPR_LINK_CHANMEM_LEN];

	zassert_equal(remappr_link_chanmem_encode(&mem, buf, sizeof(buf)),
		      (int)REMAPPR_LINK_CHANMEM_LEN);
	zassert_equal(remappr_link_chanmem_decode(buf, sizeof(buf), &back), REMAPPR_RP_OK);
	zassert_mem_equal(&back, &mem, sizeof(mem));

	zassert_equal(remappr_link_chanmem_encode(&mem, buf, sizeof(buf) - 1U),
		      REMAPPR_RP_ENOSPC);
	zassert_equal(remappr_link_chanmem_decode(buf, sizeof(buf) - 1U, &back),
		      REMAPPR_RP_ETOOSHORT);

	uint8_t bad[REMAPPR_LINK_CHANMEM_LEN];

	memcpy(bad, buf, sizeof(bad));
	bad[0] = 2U; /* unknown version */
	zassert_equal(remappr_link_chanmem_decode(bad, sizeof(bad), &back), REMAPPR_RP_EINVAL);
	memcpy(bad, buf, sizeof(bad));
	bad[2] = REMAPPR_RADIO_HOP_MAX + 1U; /* map count */
	zassert_equal(remappr_link_chanmem_decode(bad, sizeof(bad), &back), REMAPPR_RP_EINVAL);
	memcpy(bad, buf, sizeof(bad));
	bad[3] = REMAPPR_RADIO_CHANNEL_MAX + 1U; /* channel off the band */
	zassert_equal(remappr_link_chanmem_decode(bad, sizeof(bad), &back), REMAPPR_RP_EINVAL);
}

/* The hunt order: remembered map, known channels, the seed, then the band
 * without repeats — each held one full scan dwell. */
ZTEST(radio_link, test_scan_order_remembered_first)
{
	static struct remappr_link link;
	static const uint8_t seed[] = {44, 3, 90};
	const struct remappr_link_config cfg = {
		.device_type = REMAPPR_RADIO_DEV_MOUSE,
		.proto_min = 1, .proto_max = 1, .tdma = grid,
		.chan_seed = seed, .chan_seed_count = ARRAY_SIZE(seed),
	};
	const struct remappr_link_bond bond = {.version = 1, .link = {.pipe = 1}};
	const struct remappr_link_chanmem mem = {
		.map_count = 8, .map = {60, 61, 62, 63, 64, 65, 66, 44},
		.known_count = 2, .known = {61, 7},
	};
	const uint8_t want[] = {60, 61, 62, 63, 64, 65, 66, 44, 7, 3, 90, 0, 1, 2, 4};
	const uint32_t dwell = REMAPPR_LINK_SCAN_DWELL_PERIODS * PERIOD_US;
	struct remappr_link_out out;
	uint32_t now = 1000U;

	memset(&link, 0, sizeof(link));
	zassert_equal(remappr_link_init(&link, &cfg, &bond), REMAPPR_RP_OK);
	remappr_link_set_chanmem(&link, &mem);

	for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
		int acts = remappr_link_service(&link, now, &out);

		zassert_true((acts & REMAPPR_LINK_ACT_LISTEN) != 0, "listen #%u", (unsigned)i);
		zassert_equal(out.listen_channel, want[i], "candidate #%u", (unsigned)i);
		zassert_equal(remappr_link_service(&link, now + dwell / 2U, &out) &
				      REMAPPR_LINK_ACT_LISTEN,
			      0, "held for the dwell");
		now += dwell + 1U;
	}
	remappr_link_reset(&link);
}

/* A linked node remembers the map once, again only when it changes, and keeps
 * every channel it heard. */
ZTEST(radio_link, test_chanmem_learned_and_followed)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	air_run(&a, 40);
	zassert_equal(a.chmem_stores, 1U, "stored once");
	zassert_equal(a.chmem.map_count, a.hub.chanmap.count);
	zassert_mem_equal(a.chmem.map, a.hub.chanmap.map, a.hub.chanmap.count);
	zassert_equal(a.chmem.known_count, a.hub.chanmap.count);

	uint8_t old0 = a.hub.chanmap.map[0];
	const uint8_t list[] = {50, 8, 14, 20, 26, 32, 38, 44};

	zassert_equal(remappr_chanmap_plan_list(&a.hub.chanmap, list, 8U), 1);
	zassert_true(remappr_chanmap_plan_step(&a.hub.chanmap));
	air_run(&a, 40);
	zassert_equal(a.chmem_stores, 2U, "stored again on the change");
	zassert_equal(a.chmem.map[0], 50U);
	zassert_equal(a.chmem.known_count, a.hub.chanmap.count + 1U, "old + new channel");
	zassert_equal(a.chmem.known[0], old0, "the dropped channel stays known");
	air_teardown(&a);
}

/* Periods from a reboot to LINKED, for the hunt-time comparison below. */
static uint32_t periods_to_link(struct air *a)
{
	uint32_t n = 0U;

	while (remappr_link_state_get(&a->link) != REMAPPR_LINK_LINKED && n < 2000U) {
		air_run(a, 1);
		n++;
	}
	return n;
}

/* After a reboot, a node that remembers the map finds the dongle within one
 * scan dwell; without it, the dongle's moved map is only found further down
 * the seed. The dongle keeps its map across its own reboot (restore). */
ZTEST(radio_link, test_reboot_relinks_from_memory)
{
	struct air a;
	/* Move the map off channel 2 (the seed's first) to 50. */
	const uint8_t list[] = {50, 8, 14, 20, 26, 32, 38, 44};

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	zassert_equal(remappr_chanmap_plan_list(&a.hub.chanmap, list, 8U), 1);
	zassert_true(remappr_chanmap_plan_step(&a.hub.chanmap));
	air_run(&a, 40);

	struct remappr_link_bond dev_bond = a.dev_bond;
	struct remappr_hub_bond hub_bond = a.hub_bond;
	struct remappr_link_chanmem mem = a.chmem;
	struct remappr_chanmap saved = a.hub.chanmap;

	for (int remember = 1; remember >= 0; remember--) {
		air_teardown(&a);
		air_init(&a, 0, &dev_bond, &hub_bond, 1, REMAPPR_RADIO_DEV_MOUSE);
		zassert_equal(remappr_chanmap_restore(&a.hub.chanmap, saved.map, saved.count,
						      saved.map_gen, saved.pool,
						      saved.pool_count),
			      REMAPPR_RP_OK);
		if (remember) {
			remappr_link_set_chanmem(&a.link, &mem);
		}

		uint32_t n = periods_to_link(&a);

		if (remember) {
			zassert_true(n <= REMAPPR_LINK_SCAN_DWELL_PERIODS + 8U,
				     "remembered map: linked after %u periods", n);
		} else {
			zassert_true(n > REMAPPR_LINK_SCAN_DWELL_PERIODS,
				     "seed only: linked after %u periods", n);
			zassert_true(n < 2000U, "never linked");
		}
	}
	air_teardown(&a);
}

/* ---- power sleep / instant wake ------------------------------------------------ */

/* Asleep the node sends nothing and hears nothing, but keeps the session: after
 * a wake its first input lands without a search or a handshake. */
ZTEST(radio_link, test_sleep_then_instant_wake)
{
	struct air a;
	struct remappr_link_out out;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	air_run(&a, 20);

	remappr_link_sleep(&a.link);
	zassert_true(remappr_link_asleep(&a.link));

	uint32_t sent = a.uplink_frames;

	air_run(&a, 600); /* ~5 s asleep, well past beacon loss */
	zassert_equal(a.uplink_frames, sent, "asleep: no uplink (no keepalive)");
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
		      "asleep: the link state (and session) stays");

	int acts = remappr_link_wake(&a.link, a.now, &out);

	zassert_true(acts >= 0);
	zassert_false(remappr_link_asleep(&a.link));
	zassert_true((acts & REMAPPR_LINK_ACT_LISTEN) != 0, "receiver retuned on wake");
	a.dev_listen = out.listen_channel;

	struct remappr_radio_mouse m = {.dx = 7};
	uint32_t reports = a.mouse_reports;

	zassert_equal(remappr_link_input_mouse(&a.link, &m), REMAPPR_RP_OK);
	air_run(&a, 2);
	zassert_true(a.mouse_reports > reports, "first motion after wake lands at once");
	zassert_equal(a.last_mouse.dx, 7);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
		      "no search, no resume handshake");
	air_run(&a, 200);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED,
		      "beacons pick the link up again");
	air_teardown(&a);
}

ZTEST(radio_link, test_wake_when_awake_is_noop)
{
	struct air a;
	struct remappr_link_out out;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	zassert_equal(remappr_link_wake(&a.link, a.now, &out), 0);
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED);
	air_teardown(&a);
}

/* Minutes asleep with the clocks drifting apart (125 ppm here, worse than two
 * 50 ppm crystals): the drift learnt from beacons keeps the wake prediction on
 * the right dwell, so the first motion still lands without a search. */
ZTEST(radio_link, test_wake_after_drifting_sleep)
{
	struct air a;
	struct remappr_link_out out;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	a.chan_model = true;
	a.ack_uplink = true;
	for (uint32_t i = 0; i < 3000U; i++) { /* 24 s awake: learn the drift */
		a.skew += 1U;
		air_run(&a, 1);
	}
	zassert_true(a.link.drift_valid, "drift learnt");
	zassert_within(a.link.drift_ppb, 125000, 25000, "drift %d ppb", a.link.drift_ppb);

	remappr_link_sleep(&a.link);
	for (uint32_t i = 0; i < 75000U; i++) { /* 10 min asleep: 75 ms of drift */
		a.skew += 1U;
		air_run(&a, 1);
	}

	int acts = remappr_link_wake(&a.link, a.now, &out);

	zassert_true((acts & REMAPPR_LINK_ACT_LISTEN) != 0);
	a.dev_listen = out.listen_channel;

	struct remappr_radio_mouse m = {.dx = 3};
	uint32_t reports = a.mouse_reports;

	zassert_equal(remappr_link_input_mouse(&a.link, &m), REMAPPR_RP_OK);
	air_run(&a, 3);
	zassert_true(a.mouse_reports > reports, "landed on the predicted dwell");
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED, "no search");
	air_teardown(&a);
}

/* A wake prediction one dwell off: the unheard first frames make the node try
 * the neighbouring dwells, and the motion lands without a search. */
ZTEST(radio_link, test_wake_probe_finds_neighbour_dwell)
{
	struct air a;
	struct remappr_link_out out;
	const uint32_t dwell = PERIOD_US * REMAPPR_RADIO_HOP_PERIODS;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_MOUSE);
	a.chan_model = true;
	a.ack_uplink = true;
	remappr_link_sleep(&a.link);
	air_run(&a, 100);

	a.link.epoch_offset -= dwell; /* the clock guess is one dwell behind */

	int acts = remappr_link_wake(&a.link, a.now, &out);

	zassert_true(acts >= 0);
	a.dev_listen = out.listen_channel; /* deaf to the beacons: wrong dwell */

	struct remappr_radio_mouse m = {.dx = 5};
	uint32_t reports = a.mouse_reports;

	zassert_equal(remappr_link_input_mouse(&a.link, &m), REMAPPR_RP_OK);
	for (int i = 0; i < 20 && a.mouse_reports == reports; i++) {
		air_run(&a, 1);
	}
	zassert_true(a.wrong_channel_tx > 0U, "the first guess missed");
	zassert_true(a.mouse_reports > reports, "a neighbouring dwell was heard");
	zassert_equal(a.last_mouse.dx, 5);
	zassert_equal(a.link.wake_probe, 0U, "probe done once heard");
	zassert_equal(remappr_link_state_get(&a.link), REMAPPR_LINK_LINKED, "no search");
	air_teardown(&a);
}

/* ---- KBD_EXT (audit 2026-11 #50) ----------------------------------------------- */

/* Usages 0x78..0xA7 ride KBD_EXT and land in the hub's merged NKRO report, and
 * the release goes through too. */
ZTEST(radio_link, test_kbd_ext_reaches_the_hub)
{
	struct air a;
	uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD] = {0};
	const uint8_t ro = 0x87U; /* International1 (Ro) */
	const size_t byte = 1U + (ro >> 3); /* in the merged report */

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;

	ext[(ro >> 3) - REMAPPR_KBD_BASE_BITMAP_BYTES] = (uint8_t)(1U << (ro & 7U));
	zassert_equal(remappr_link_input_kbd_ext(&a.link, ext), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_kbd_full[byte], 1U << (ro & 7U), "Ro held on the host");

	memset(ext, 0, sizeof(ext));
	zassert_equal(remappr_link_input_kbd_ext(&a.link, ext), REMAPPR_RP_OK);
	air_run(&a, 4);
	zassert_equal(a.last_kbd_full[byte], 0U, "and released");
	air_teardown(&a);
}

/* An instant tap — press and release before the next slot (a hold-tap
 * resolved as tap, a macro, a tap-dance) — still reaches the host: the
 * release queues behind the press instead of overwriting it unsent. */
ZTEST(radio_link, test_kbd_ext_instant_tap_not_lost)
{
	struct air a;
	uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD] = {0};
	const uint8_t lang1 = 0x90U; /* LANG1 (Hangul / Kana on) */
	const size_t byte = 1U + (lang1 >> 3);
	const uint8_t bit = (uint8_t)(1U << (lang1 & 7U));

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	air_run(&a, 2);
	memset(a.kbd_full_seen, 0, sizeof(a.kbd_full_seen));

	ext[(lang1 >> 3) - REMAPPR_KBD_BASE_BITMAP_BYTES] = bit;
	zassert_equal(remappr_link_input_kbd_ext(&a.link, ext), REMAPPR_RP_OK);
	memset(ext, 0, sizeof(ext));
	zassert_equal(remappr_link_input_kbd_ext(&a.link, ext), REMAPPR_RP_OK);
	air_run(&a, 6);

	zassert_equal(a.kbd_full_seen[byte] & bit, bit, "the press reached the host");
	zassert_equal(a.last_kbd_full[byte], 0U, "and the release after it");
	air_teardown(&a);
}

/* A burst longer than the queue folds into its newest state; the first state
 * stays on the air until it is delivered. */
ZTEST(radio_link, test_kbd_ext_queue_folds)
{
	struct remappr_link link;
	uint8_t ext[REMAPPR_RADIO_KBD_EXT_PAYLOAD] = {0};

	memset(&link, 0, sizeof(link));
	link.state = REMAPPR_LINK_LINKED;
	for (uint8_t i = 0; i < REMAPPR_LINK_KBD_QUEUE_DEPTH + 3U; i++) {
		ext[0] = (uint8_t)(i + 1U);
		zassert_equal(remappr_link_input_kbd_ext(&link, ext), REMAPPR_RP_OK);
	}
	zassert_equal(link.kbd_ext[0], 1U, "the first state is still on the air");
	zassert_equal(link.kbd_ext_q_count, REMAPPR_LINK_KBD_QUEUE_DEPTH);
	zassert_equal(link.kbd_ext_q[(link.kbd_ext_q_head + link.kbd_ext_q_count - 1U) %
				     REMAPPR_LINK_KBD_QUEUE_DEPTH][0],
		      REMAPPR_LINK_KBD_QUEUE_DEPTH + 3U, "the burst folded into the newest");
}

/* Link speed plan S2: a relayed request opens the poll window (uplinks every
 * poll_us), it closes poll_linger_us after the last activity, and the same
 * sealed request delivered twice (ACK payload + beacon fallback, S1) is a
 * harmless replay. */
ZTEST(radio_link, test_poll_window_after_relayed_request)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	/* Poll at exactly the owner-slot spacing: the case that slipped a slot. */
	const uint32_t spacing = grid.tick_us * grid.kbd_every;

	remappr_link_set_poll(&a.link, spacing, 4U * PERIOD_US);

	uint8_t pipe = a.dev_bond.link.pipe;
	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x21, 0x07, 0x00, 0x00, 0x00, 0x04, 0x55, 0x00, 0x00,
	};
	struct remappr_hub_out hout;
	struct remappr_link_out lout;

	air_run(&a, 2);
	uint32_t before = a.uplink_frames;

	air_run(&a, 4);
	const uint32_t idle = a.uplink_frames - before;

	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX);
	zassert_true(a.link.polling, "request opens the window");

	/* The duplicate copy is dropped as a replay, not an auth failure. */
	zassert_equal(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout), REMAPPR_RP_OK);
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_RX_REPLAY], 1U);
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_RX_AUTH], 0U);

	before = a.uplink_frames;
	air_run(&a, 2);
	const uint32_t polled = a.uplink_frames - before;

	/* A poll in every owner slot (one of slack at the window edges). */
	const uint32_t slots = 2U * grid.ticks / grid.kbd_every;

	zassert_true(polled >= slots - 2U && polled > 4U * idle,
		     "polling: %u uplinks in 2 periods of %u slots (idle %u in 4)", polled,
		     slots, idle);

	/* On HW a TX lands a little after its slot opens; a poll must still be due
	 * at the next owner slot, not the one after. */
	const uint32_t slot = a.link.kbd_tx.last_tx_us;

	a.link.kbd_tx.last_tx_us = slot + 50U;
	zassert_true(remappr_kbd_tx_due(&a.link.kbd_tx, slot + spacing),
		     "a poll is due at the next owner slot after a late TX");
	a.link.kbd_tx.last_tx_us = slot;

	air_run(&a, 4); /* past the linger */
	zassert_false(a.link.polling, "window closes after the linger");
	zassert_equal(a.link.kbd_tx.poll_us, 0U);
	before = a.uplink_frames;
	air_run(&a, 4);
	zassert_true(a.uplink_frames - before <= idle + 1U, "back to the keepalive");

	/* poll 0 = never polls. */
	remappr_link_set_poll(&a.link, 0U, 0U);
	zassert_equal(remappr_hub_tx_control(&a.hub, pipe, req, sizeof(req), &hout),
		      REMAPPR_HUB_ACT_TX);
	(void)remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout);
	zassert_false(a.link.polling);
	air_teardown(&a);
}

/* A burst of reported reply losses longer than the retry count (one bad
 * channel, re-sent every owner slot) no longer drops the reply: the retries
 * span two channel dwells before giving up. */
ZTEST(radio_link, test_ctrl_reply_survives_fast_loss_burst)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	zassert_equal(remappr_hub_set_short_id(&a.hub, a.dev_bond.link.pipe, 7), REMAPPR_RP_OK);

	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x68, 7, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out lreply;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now, &lreply),
		      REMAPPR_RP_OK);
	a.drop_ctrl = REMAPPR_LINK_CTRL_RETRY_MAX + 4U;
	air_run(&a, 2U * REMAPPR_RADIO_HOP_PERIODS + 4U);

	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_GAVE_UP], 0U, "not given up");
	zassert_true(a.ctrl_reports > 0U, "the reply got through");
	zassert_mem_equal(a.last_ctrl, rsp, sizeof(rsp));
	air_teardown(&a);
}

/* A reply stuck in retries (interference) must not hold a key press back: it
 * gives every other owner slot to the changed input, so the press reaches the
 * dongle well inside its failsafe while the reply is still retrying, and the
 * reply still gets through after. HW: input held behind a reply retrying for
 * two dwells tripped the failsafe and re-pressed keys. */
ZTEST(radio_link, test_input_not_held_behind_reply_retries)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	zassert_equal(remappr_hub_set_short_id(&a.hub, a.dev_bond.link.pipe, 7), REMAPPR_RP_OK);

	const uint8_t rsp[] = {
		0xE2, 2, 0x00, 0x80, 0x68, 7, 0x00, 0x00, 0x00, 0x04, 0x55, 0, 0,
	};
	struct remappr_link_out lreply;

	zassert_equal(remappr_link_send_ctrl(&a.link, rsp, sizeof(rsp), a.now, &lreply),
		      REMAPPR_RP_OK);
	a.drop_ctrl = UINT8_MAX; /* every reply send fails until cleared below */
	air_run(&a, 1);

	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	uint32_t reports_before = a.kbd_reports;

	nkro[1] = 0x10; /* usage 0x04 'a' */
	zassert_equal(remappr_link_input_kbd(&a.link, nkro), REMAPPR_RP_OK);
	air_run(&a, 1);

	zassert_equal(a.ctrl_reports, 0U, "the reply is still retrying");
	zassert_true(a.kbd_reports > reports_before, "the press got through meanwhile");
	zassert_mem_equal(a.last_kbd, nkro, sizeof(nkro));

	a.drop_ctrl = 0U; /* the interference ends inside the retry floor */
	air_run(&a, 2U * REMAPPR_RADIO_HOP_PERIODS + 4U);
	zassert_equal(a.link.stat_relay[REMAPPR_RELAY_TX_GAVE_UP], 0U, "not given up");
	zassert_true(a.ctrl_reports > 0U, "the reply got through");
	zassert_mem_equal(a.last_ctrl, rsp, sizeof(rsp));
	air_teardown(&a);
}

/* S2 poll window: between beacons the radio stays transmitting (no receive /
 * transmit re-init per poll), goes back to receive before each beacon so the
 * link stays synced across many dwells, and is left on receive once the window
 * closes. */
ZTEST(radio_link, test_poll_holds_transmitter_between_beacons)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	remappr_link_set_poll(&a.link, 1000U, 6U * REMAPPR_RADIO_HOP_PERIODS * PERIOD_US);

	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x21, 0x07, 0x00, 0x00, 0x00, 0x04, 0x55, 0x00, 0x00,
	};
	struct remappr_hub_out hout;
	struct remappr_link_out lout;

	air_run(&a, 2);
	zassert_equal(remappr_hub_tx_control(&a.hub, a.dev_bond.link.pipe, req, sizeof(req),
					     &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX);

	const uint32_t beacon_before = a.link.beacon_epoch;

	air_run(&a, 4U * REMAPPR_RADIO_HOP_PERIODS);
	zassert_true(a.held_tx > 0U, "polls held the transmitter");
	zassert_equal(a.link.state, REMAPPR_LINK_LINKED, "still linked");
	zassert_true(a.link.synced, "still synced");
	zassert_true(a.link.beacon_epoch != beacon_before, "beacons heard while polling");
	zassert_equal(a.link.stat_resync, 0U, "no resync");

	air_run(&a, 4U * REMAPPR_RADIO_HOP_PERIODS); /* past the linger */
	zassert_false(a.link.polling);
	zassert_false(a.link.ptx_held, "released when the window closed");
	zassert_true(a.dev_listening, "the radio is back on receive");
	air_teardown(&a);
}

/* S2: a polling node keeps hearing the dongle's beacon (one dwell in four,
 * REMAPPR_LINK_POLL_BEACON_EVERY), which comes once per dwell on that dwell's
 * NEW channel. A poll in the slot right before it kept
 * the radio busy (TX, ACK wait, receive re-init: ~1.2 ms on HW) through the
 * beacon, so a polling node heard about one beacon a second and drifted. */
ZTEST(radio_link, test_polling_node_hears_each_dwell_beacon)
{
	struct air a;

	pair_to_linked(&a, REMAPPR_RADIO_DEV_KEYBOARD);
	a.ack_uplink = true;
	a.dwell_beacons = true; /* as on HW: anchor on a dwell beacon first */
	air_run(&a, 2U * REMAPPR_RADIO_HOP_PERIODS);
	a.rx_follows_tx = true;
	a.tx_busy_us = 1200U;
	remappr_link_set_poll(&a.link, 1000U, 12U * REMAPPR_RADIO_HOP_PERIODS * PERIOD_US);

	const uint8_t req[] = {
		0xE2, 2, 0x00, 0x00, 0x21, 0x07, 0x00, 0x00, 0x00, 0x04, 0x55, 0x00, 0x00,
	};
	struct remappr_hub_out hout;
	struct remappr_link_out lout;

	air_run(&a, REMAPPR_RADIO_HOP_PERIODS);
	zassert_equal(remappr_hub_tx_control(&a.hub, a.dev_bond.link.pipe, req, sizeof(req),
					     &hout),
		      REMAPPR_HUB_ACT_TX);
	zassert_true(remappr_link_rx(&a.link, hout.tx, hout.tx_len, a.now, &lout) &
		     REMAPPR_LINK_ACT_CTRL_RX);
	zassert_true(a.link.polling);

	const uint32_t dwells = 8U;
	const uint32_t heard_before = a.beacons_heard;

	air_run(&a, dwells * REMAPPR_RADIO_HOP_PERIODS);
	zassert_true(a.link.polling, "still polling");
	/* One in REMAPPR_LINK_POLL_BEACON_EVERY: enough to stay synced. */
	zassert_true(a.beacons_heard - heard_before >= dwells / 4U, /* POLL_BEACON_EVERY */
		     "heard %u beacons in %u dwells while polling",
		     a.beacons_heard - heard_before, dwells);
	zassert_true(a.link.synced, "still synced");
	zassert_equal(a.link.stat_resync, 0U, "no resync");
	air_teardown(&a);
}
