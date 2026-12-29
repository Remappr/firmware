/*
 * A member's own function reports (docs/plans/universal-device-model.md §9.2):
 * when they leave, behind what, and what a parent has to show first.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/config_store.h>
#include <remappr/config_sync.h>
#include <remappr/function.h>
#include <remappr/node_bus.h>
#include <remappr/node_timesync.h>

#include "blob_builder.h"
#include "node_bus_internal.h"
#include "wire.h"

#define TAKES REMAPPR_NODE_CAP_FN_REPORT
#define MY_ID 5U

static int submit(const struct pad *p)
{
	return remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, p->b, sizeof(p->b));
}

static size_t reports(void)
{
	return wire_times(UP, REMAPPR_PKT_FN_REPORT);
}

static const struct sent *report(size_t n)
{
	const struct sent *s = wire_nth(UP, REMAPPR_PKT_FN_REPORT, n);

	zassert_not_null(s, "report %zu was not sent (%zu were)", n, reports());
	return s;
}

static void is_pad(const struct sent *s, const struct pad *p)
{
	struct remappr_fn_report r;

	zassert_ok(remappr_fn_report_decode(s->pl, s->h.len, &r));
	zassert_mem_equal(r.data, p->b, sizeof(p->b));
}

static void before(void *f)
{
	ARG_UNUSED(f);
	wire_us_per_byte = 10U;
	leave(DN);
	leave(UP);
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, MY_ID);
	wire_clear();
}
ZTEST_SUITE(fn_report_member, NULL, wire_setup, before, NULL, NULL);

ZTEST(fn_report_member, test_frame)
{
	const struct pad p = pad(1, 100);

	zassert_ok(submit(&p));
	k_sleep(K_MSEC(5));
	zassert_equal(reports(), 1);
	is_pad(report(0), &p);
	zassert_equal(report(0)->h.src, MY_ID, "the short-id, not the node-id");
	zassert_equal(report(0)->h.dst, REMAPPR_CTRL_BROADCAST);
	zassert_equal(report(0)->h.hop_limit, 0, "a node without the packet must not pass it on");
}

ZTEST(fn_report_member, test_arguments)
{
	const struct pad p = pad(1, 0);

	zassert_equal(remappr_node_bus_fn_report(3, p.b, sizeof(p.b)), -EINVAL);
	zassert_equal(remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, p.b, 16), -EINVAL);
	zassert_equal(remappr_node_bus_fn_report(REMAPPR_FN_REPORT_GAMEPAD, NULL, 17), -EINVAL);
	k_sleep(K_MSEC(20));
	zassert_equal(reports(), 0);
}

/* A forwarder hands the state over in every pass of its loop. */
ZTEST(fn_report_member, test_the_same_state_again_wakes_nobody)
{
	const struct pad p = pad(1, 100);

	zassert_ok(submit(&p));
	k_sleep(K_MSEC(5));
	k_sched_lock();
	k_sem_reset(&nb_wake);
	zassert_ok(submit(&p));
	const unsigned int same = k_sem_count_get(&nb_wake);

	zassert_ok(submit(&(struct pad){.b = {[0] = 3, [4] = 8U}}));
	const unsigned int other = k_sem_count_get(&nb_wake);

	k_sched_unlock();
	zassert_equal(same, 0U);
	zassert_equal(other, 1U);
	k_sleep(K_MSEC(5));
	zassert_equal(reports(), 2);

	/* After a rejoin the bus has forgotten it: the same state is news. */
	leave(UP);
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, MY_ID);
	k_sched_lock();
	k_sem_reset(&nb_wake);
	zassert_ok(submit(&(struct pad){.b = {[0] = 3, [4] = 8U}}));
	const unsigned int again = k_sem_count_get(&nb_wake);

	k_sched_unlock();
	zassert_equal(again, 1U);
}

/* Whether the coordinator has a gamepad is the parent's cap and function bit together. */
ZTEST(fn_report_member, test_taken)
{
	zassert_true(remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD));
	zassert_false(remappr_node_bus_fn_report_taken(3U), "another function");
	rx_hello(UP, TAKES, REMAPPR_FN_KBD);
	k_sleep(K_MSEC(5));
	zassert_false(remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD));
	rx_hello(UP, 0U, REMAPPR_FN_GAMEPAD);
	k_sleep(K_MSEC(5));
	zassert_false(remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD));
	rx_hello(UP, TAKES, REMAPPR_FN_GAMEPAD);
	k_sleep(K_MSEC(5));
	zassert_true(remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD));
	leave(UP);
	zassert_false(remappr_node_bus_fn_report_taken(REMAPPR_FN_REPORT_GAMEPAD));
}

/* Changes that come while the wire is busy are not queued up: the newest goes. */
ZTEST(fn_report_member, test_latest_wins)
{
	struct pad p;

	for (int i = 1; i <= 50; i++) {
		p = pad(1, (int16_t)(i * 100));
		zassert_ok(submit(&p));
	}
	k_sleep(K_MSEC(10));
	zassert_equal(reports(), 1);
	is_pad(report(0), &p);
}

/* The key release is submitted after the report and still leaves before it. */
ZTEST(fn_report_member, test_key_release_passes_a_waiting_report)
{
	const struct remappr_input_event down = {
		.kind = REMAPPR_INPUT_KEY, .pressed = true, .input_id = 0x04,
	};
	struct remappr_input_event up = down;
	const struct pad p = pad(1, 100);

	up.pressed = false;
	zassert_ok(remappr_node_bus_submit_input(&down));
	k_sleep(K_MSEC(5));
	wire_clear();

	zassert_ok(submit(&p));
	zassert_ok(remappr_node_bus_submit_input(&up));
	k_sleep(K_MSEC(5));
	zassert_equal(wire_count, 2);
	zassert_true(wire_log[0].input && !wire_log[0].ev.pressed, "the release goes first");
	is_pad(&wire_log[1], &p);
}

/* A key that comes at any moment of a stick at full rate waits for one frame at most. */
ZTEST(fn_report_member, test_key_waits_for_one_frame)
{
	uint32_t worst = 0;

	for (int i = 0; i < 200; i++) {
		const struct pad p = pad(0, (int16_t)(1000 + i));
		const struct remappr_input_event ev = {
			.kind = REMAPPR_INPUT_KEY, .pressed = (i & 1) == 0, .input_id = 0x04,
		};

		if (i % 50 == 0) {
			run_ms(1); /* the parent is alive */
		}
		zassert_ok(submit(&p));
		k_sleep(K_USEC(2000 + (i % 7) * 100));
		wire_clear();
		if (i % 3 != 0) {
			(void)submit(&(struct pad){.b = {[0] = (uint8_t)i, [4] = 8U}});
			k_sleep(K_USEC((i % 5) * 100));
		}

		const uint32_t at = remappr_node_bus_ts_now();

		zassert_ok(remappr_node_bus_submit_input(&ev));
		k_sleep(K_MSEC(3));
		for (size_t n = 0; n < wire_count; n++) {
			if (wire_log[n].input) {
				worst = MAX(worst, wire_log[n].at_us - at);
			}
		}
	}
	TC_PRINT("a key waited %u us at most\n", worst);
	/* 38 bytes of a report, or one heartbeat (~40); the clock steps 100 us. */
	zassert_true(worst > 0U && worst <= 600U, "a key waited %u us", worst);
}

/* Only axes changed: 2 ms apart at least, and the last position does arrive. */
ZTEST(fn_report_member, test_axes_are_capped)
{
	struct pad p;

	for (int i = 1; i <= 400; i++) { /* 100 ms, a change every 250 us or so */
		p = pad(0, (int16_t)(i * 10));
		zassert_ok(submit(&p));
		k_sleep(K_USEC(200));
	}
	k_sleep(K_MSEC(10));

	const size_t n = reports();

	for (size_t i = 1; i < n; i++) {
		zassert_true(report(i)->at_us - report(i - 1)->at_us >= 2000U, "%u us apart",
			     report(i)->at_us - report(i - 1)->at_us);
	}
	zassert_true(n >= 40U && n <= 70U, "%zu reports", n);
	is_pad(report(n - 1), &p);
	zassert_equal(report(n - 1)->pl[2], (uint8_t)(report(0)->pl[2] + n - 1), "seq counts");
}

/* A pending change of an axis must not wait for the bus's 10 ms tick. */
ZTEST(fn_report_member, test_capped_change_leaves_on_time)
{
	const struct pad a = pad(0, 100), b = pad(0, 200);

	zassert_ok(submit(&a));
	k_sleep(K_USEC(500));
	zassert_ok(submit(&b));
	k_sleep(K_MSEC(9));
	zassert_equal(reports(), 2);
	zassert_within(report(1)->at_us - report(0)->at_us, 2200, 200);
	is_pad(report(1), &b);
}

/* Buttons and the hat do not wait, and take the newest axes with them. */
ZTEST(fn_report_member, test_buttons_and_hat_go_at_once)
{
	const struct pad stick = pad(0, 100), more = pad(0, 200), button = pad(2, 200);
	struct pad hat = button;

	hat.b[4] = 2U;
	zassert_ok(submit(&stick));
	k_sleep(K_USEC(500));
	zassert_ok(submit(&more));
	zassert_ok(submit(&button));
	k_sleep(K_USEC(500));
	zassert_ok(submit(&hat));
	k_sleep(K_USEC(500));
	zassert_equal(reports(), 3);
	is_pad(report(1), &button);
	zassert_true(report(1)->at_us - report(0)->at_us < 1000U);
	is_pad(report(2), &hat);
	zassert_true(report(2)->at_us - report(1)->at_us < 1000U);
}

/* Held: again every 250 ms. At rest: sent once, then silence. */
ZTEST(fn_report_member, test_repeats_until_at_rest)
{
	const struct pad held = pad(4, 0), rest = pad(0, 0);

	zassert_ok(submit(&held));
	run_ms(1100);
	zassert_equal(reports(), 5, "%zu reports in 1.1 s", reports());
	for (size_t i = 0; i < 5; i++) {
		is_pad(report(i), &held);
		zassert_true(i == 0 || IN_RANGE(report(i)->at_us - report(i - 1)->at_us, 250000,
						262000));
	}
	wire_clear();
	zassert_ok(submit(&rest));
	run_ms(1000);
	zassert_equal(reports(), 1);
	is_pad(report(0), &rest);

	/* The same state once more is no news. */
	wire_clear();
	zassert_ok(submit(&rest));
	run_ms(500);
	zassert_equal(reports(), 0);
}

/* The first report after a join goes out whatever it says. */
ZTEST(fn_report_member, test_first_report_goes_out_at_rest)
{
	const struct pad rest = pad(0, 0);

	zassert_ok(submit(&rest));
	run_ms(600);
	zassert_equal(reports(), 1);
}

ZTEST(fn_report_member, test_only_to_a_parent_that_takes_it)
{
	const struct pad p = pad(1, 100);

	/* It stops taking them while a button is held: nothing repeats. */
	zassert_ok(submit(&p));
	run_ms(300);
	rx_hello(UP, 0U, REMAPPR_FN_GAMEPAD);
	k_sleep(K_MSEC(20));
	wire_clear();
	run_ms(600);
	zassert_equal(submit(&p), -ENOTSUP);
	run_ms(600);
	zassert_equal(reports(), 0, "a report to a parent without the bit");
	zassert_true(remappr_node_bus_port_ready(UP));

	/* It takes them again: only what is submitted from now on. */
	rx_hello(UP, TAKES, REMAPPR_FN_GAMEPAD);
	run_ms(600);
	zassert_equal(reports(), 0);
	zassert_ok(submit(&p));
	k_sleep(K_MSEC(5));
	zassert_equal(reports(), 1);

	leave(UP);
	zassert_equal(submit(&p), -EAGAIN);
	wire_clear();
	k_sleep(K_MSEC(600));
	zassert_equal(reports(), 0);
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, MY_ID);
	run_ms(600);
	zassert_equal(reports(), 0, "a state from before the link went");
}

/* A coordinator that restarts faster than its silence shows: a new join, no departure.
 * It knows nothing of the held button, and may even hand out the same id. */
ZTEST(fn_report_member, test_held_state_follows_a_quick_rejoin)
{
	const struct pad p = pad(1, 100);

	zassert_ok(submit(&p));
	k_sleep(K_MSEC(20));
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, 7U);
	k_sleep(K_MSEC(20));
	zassert_equal(reports(), 1);
	is_pad(report(0), &p);
	zassert_equal(report(0)->h.src, 7U);
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, 7U);
	k_sleep(K_MSEC(20));
	zassert_equal(reports(), 1);
}

/* What the bus sends by itself is not something the user did: not the repeats of a
 * held state, nor the one more after a new join. */
ZTEST(fn_report_member, test_own_repeats_are_no_activity)
{
	const struct pad throttle = pad(0, -32767);

	zassert_ok(submit(&throttle));
	run_ms(1500);
	zassert_true(reports() >= 5U);
	zassert_true(gone_idle());
	join_parent(TAKES, REMAPPR_FN_GAMEPAD, MY_ID);
	k_sleep(K_MSEC(20));
	zassert_equal(reports(), 1);
	zassert_true(gone_idle());
}

/* Our heartbeat tells the parent which answer we hold. */
ZTEST(fn_report_member, test_heartbeat_says_what_the_parent_told_us)
{
	static const struct {
		uint32_t caps, functions;
		uint8_t flags;
	} c[] = {
		{0U, REMAPPR_FN_GAMEPAD, 0U},
		{TAKES, 0U, REMAPPR_NODE_HB_FLAG_FN_REPORT},
		{TAKES, REMAPPR_FN_GAMEPAD,
		 REMAPPR_NODE_HB_FLAG_FN_REPORT | REMAPPR_NODE_HB_FLAG_FN_GAMEPAD},
	};

	for (size_t i = 0; i < ARRAY_SIZE(c); i++) {
		rx_hello(UP, c[i].caps, c[i].functions);
		k_sleep(K_MSEC(10));
		wire_clear();
		run_ms(100);

		const struct sent *s = wire_nth(UP, REMAPPR_PKT_HEARTBEAT, 0);

		zassert_not_null(s);
		zassert_equal(s->pl[8 + 3], c[i].flags, "case %zu: flags 0x%02x", i, s->pl[8 + 3]);
	}
}

/* A button held while configs are pulled without a pause from a parent that answers at
 * once. A repeat waits for a gap in the requests, which is short: on a wire at a tenth
 * of our speed it is less than 100 ms late. The coordinator waits for repeats 500 ms
 * longer than the bus waits for a sign of life (cluster_gamepad.c, SILENT_MS). */
static void pull_while_held(uint32_t us_per_byte, uint32_t late_us)
{
	static uint8_t body[CONFIG_REMAPPR_NODE_BUS_CONFIG_MAX_BYTES];
	const struct pad held = pad(1, 0);
	uint32_t asked = 0, worst = 0;

	for (size_t i = 0; i < sizeof(body); i++) {
		body[i] = (uint8_t)i;
	}
	wire_us_per_byte = us_per_byte;
	zassert_ok(submit(&held));
	for (int i = 0; i < 3000; i++) {
		const struct sent *req = wire_nth(UP, REMAPPR_PKT_CONFIG_SYNC, asked);

		if (i % 100 == 0) {
			rx_heartbeat(UP, 100U + (uint32_t)i, 0x1234U + (uint32_t)i);
		}
		if (req != NULL) {
			struct remappr_cfgsync_req r;

			zassert_ok(remappr_cfgsync_req_decode(req->pl, req->h.len, &r));
			asked++;
			if (r.offset < sizeof(body)) {
				const struct remappr_cfgsync_chunk c = {
					.version = r.version, .offset = r.offset,
					.total_len = sizeof(body),
					.blob_crc = 0x1234U + r.version - 100U,
					.len = (uint16_t)MIN(sizeof(body) - r.offset, 40U),
					.data = &body[r.offset],
				};
				uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];

				rx_control(UP, REMAPPR_PKT_CONFIG_SYNC, 0, pl,
					   (uint16_t)remappr_cfgsync_chunk_encode(&c, pl,
										  sizeof(pl)));
			}
		}
		k_sleep(K_MSEC(1));
	}
	zassert_true(asked > 20U, "nothing was pulled (%u requests)", asked);
	zassert_true(reports() >= 10U);
	for (size_t i = 1; i < reports(); i++) {
		worst = MAX(worst, report(i)->at_us - report(i - 1)->at_us);
	}
	TC_PRINT("%u us a byte: %u requests, a repeat after %u us at most\n", us_per_byte, asked,
		 worst);
	zassert_true(worst < 250000U + late_us, "a repeat came after %u us", worst);
}

ZTEST(fn_report_member, test_a_config_pull_holds_no_repeat_back)
{
	pull_while_held(10U, 100000U);
}

ZTEST(fn_report_member, test_a_config_pull_on_a_slow_wire)
{
	pull_while_held(100U, 100000U);
}

/* Reports that ask for all of a slow wire: everything else still goes on time, and
 * a config is pulled and adopted meanwhile. */
ZTEST(fn_report_member, test_a_stream_starves_nothing)
{
	static const uint16_t binds[2];
	struct remappr_blob_header hdr;
	size_t last_hb = 0, chunks = 0;
	struct bb blob;

	bb_init(&blob);
	bb_layer(&blob, 1, 2, 200, 0);
	bb_behaviors_begin(&blob, 1);
	bb_behavior(&blob, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behaviors_end(&blob);
	bb_bindings(&blob, binds, 2);
	bb_finalize(&blob, 2, 1, 7);
	zassert_ok(remappr_blob_validate(blob.buf, blob.len, &hdr));

	wire_us_per_byte = 100U; /* a report takes 3.8 ms, and there is always one */
	const uint32_t t0 = remappr_node_bus_ts_now();

	for (int i = 0; i < 2000; i++) {
		const struct pad p = pad((uint32_t)i, (int16_t)i);

		zassert_ok(submit(&p));
		if (i % 100 == 0) {
			rx_heartbeat(UP, hdr.config_version, hdr.crc32);
		}
		const struct sent *req = wire_nth(UP, REMAPPR_PKT_CONFIG_SYNC, chunks);

		if (req != NULL) {
			struct remappr_cfgsync_req r;

			zassert_ok(remappr_cfgsync_req_decode(req->pl, req->h.len, &r));

			const uint16_t len = (uint16_t)MIN(blob.len - r.offset, 40U);
			const struct remappr_cfgsync_chunk c = {
				.version = hdr.config_version, .offset = r.offset,
				.total_len = blob.len, .blob_crc = hdr.crc32, .len = len,
				.data = &blob.buf[r.offset],
			};
			uint8_t pl[REMAPPR_CTRL_MAX_PAYLOAD];

			rx_control(UP, REMAPPR_PKT_CONFIG_SYNC, 0, pl,
				   (uint16_t)remappr_cfgsync_chunk_encode(&c, pl, sizeof(pl)));
			chunks++;
		}
		k_sleep(K_MSEC(1));
	}
	const uint32_t span_ms = (remappr_node_bus_ts_now() - t0) / 1000U;

	zassert_true(reports() * 39U > span_ms * 10U * 6U / 10U,
		     "the wire was not busy (%zu reports)", reports());
	zassert_equal(remappr_node_bus_config_version(), 7, "the config was not adopted");
	zassert_true(chunks > 1U);
	for (size_t i = 1; i < wire_times(UP, REMAPPR_PKT_HEARTBEAT); i++) {
		const uint32_t gap = wire_nth(UP, REMAPPR_PKT_HEARTBEAT, i)->at_us -
				     wire_nth(UP, REMAPPR_PKT_HEARTBEAT, i - 1)->at_us;

		zassert_true(gap < 75000U, "a heartbeat after %u us", gap);
		last_hb = i;
	}
	zassert_true(last_hb >= span_ms / 75U, "%zu heartbeats", last_hb);
	zassert_true(wire_times(UP, REMAPPR_PKT_TIME_SYNC) >= span_ms / 250U, "%zu time syncs",
		     wire_times(UP, REMAPPR_PKT_TIME_SYNC));
}

/* The coordinator, @p ahead_us ahead of us, answers our last SYNC_REQ as it does
 * every one: addressed to the short-id it granted on that port. */
static void answer_sync(uint16_t granted, uint32_t ahead_us)
{
	const size_t asked = wire_times(UP, REMAPPR_PKT_TIME_SYNC);

	zassert_true(asked > 0U, "no SYNC_REQ");

	const struct sent *s = wire_nth(UP, REMAPPR_PKT_TIME_SYNC, asked - 1U);
	struct remappr_sync_req req;
	uint8_t pl[REMAPPR_SYNC_RESP_WIRE];

	zassert_ok(remappr_sync_req_decode(s->pl, s->h.len, &req));

	const struct remappr_sync_resp resp = {
		.t1 = req.t1, .t2 = req.t1 + ahead_us, .t3 = req.t1 + ahead_us,
	};
	const struct remappr_ctrl_header h = {
		.len = sizeof(pl), .type = REMAPPR_PKT_TIME_SYNC, .dst = granted, .hop_limit = 8,
	};

	zassert_equal(remappr_sync_resp_encode(&resp, pl, sizeof(pl)), sizeof(pl));
	rx_header(UP, &h, pl);
	k_sleep(K_MSEC(20));
}

/* A coordinator restarts inside the heartbeat timeout and grants another short-id, but
 * its NODE_INFO is lost. Its answer to our next time sync names the id too: what is held
 * comes back under it, on the new clock. We ask as soon as it greets; @p both: that
 * answer is lost as well, and the regular sync heals it. */
static void lose_node_info(bool both)
{
	const uint16_t new_id = MY_ID - 1U;
	const uint32_t ahead_us = 100000000U;
	struct remappr_input_event key = {
		.kind = REMAPPR_INPUT_KEY, .pressed = true, .input_id = 0x04,
	};
	const struct pad p = pad(1, 100);
	const struct sent *s;

	zassert_ok(remappr_node_bus_submit_input(&key));
	zassert_ok(submit(&p));
	k_sleep(K_MSEC(20));

	wire_clear();
	rx_hello(UP, TAKES | REMAPPR_NODE_CAP_INPUT_REFRESH, REMAPPR_FN_GAMEPAD);
	k_sleep(K_MSEC(5)); /* NODE_INFO would come here */
	if (both) {
		wire_clear();
		run_ms(CONFIG_REMAPPR_NODE_BUS_RESYNC_MS + 50U);
	}
	answer_sync(new_id, ahead_us);
	zassert_equal(remappr_node_bus_my_short_id(), new_id, "still short-id %u",
		      remappr_node_bus_my_short_id());
	answer_sync(new_id, ahead_us); /* the sync a new id starts */
	zassert_true(remappr_node_bus_port_ready(UP));
	zassert_within((int32_t)(remappr_node_bus_cluster_now_us() - remappr_node_bus_ts_now()),
		       (int32_t)ahead_us, 50000, "still on the old clock"); /* the late answer */

	wire_clear();
	run_ms(CONFIG_REMAPPR_NODE_BUS_INPUT_REFRESH_MS + 300U);
	zassert_equal(report(0)->h.src, new_id);
	is_pad(report(0), &p);
	s = wire_nth(UP, REMAPPR_PKT_STATE_SNAPSHOT, 0);
	zassert_not_null(s, "no snapshot of the held key");
	zassert_mem_equal(s->pl, ((uint8_t[]){1, (uint8_t)new_id, 0x04, 0}), 4);

	wire_clear();
	key.pressed = false;
	zassert_ok(remappr_node_bus_submit_input(&key));
	k_sleep(K_MSEC(5));
	zassert_true(wire_log[0].input && wire_log[0].ev.src == new_id);
}

ZTEST(fn_report_member, test_a_lost_node_info_heals)
{
	lose_node_info(false);
}

ZTEST(fn_report_member, test_a_lost_node_info_and_sync_heal)
{
	lose_node_info(true);
}

/* An answer that names our id, or none (a coordinator that granted nothing yet, a
 * broadcast), changes nothing and starts no second sync. */
ZTEST(fn_report_member, test_an_ordinary_sync_keeps_the_id)
{
	static const uint16_t dst[] = {MY_ID, 0U, REMAPPR_CTRL_BROADCAST};

	ARRAY_FOR_EACH(dst, i) {
		wire_clear();
		run_ms(CONFIG_REMAPPR_NODE_BUS_RESYNC_MS + 10U);

		const size_t asked = wire_times(UP, REMAPPR_PKT_TIME_SYNC);

		answer_sync(dst[i], 0U);
		zassert_equal(remappr_node_bus_my_short_id(), MY_ID);
		zassert_equal(wire_times(UP, REMAPPR_PKT_TIME_SYNC), asked);
	}
}
