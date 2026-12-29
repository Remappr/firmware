/*
 * The coordinator of the node under test (see parent.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <remappr/node_election.h>
#include <remappr/node_timesync.h>

#include "parent.h"

#define BEAT_MS (CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS / 4)
#define ID      5U

static const struct device *const uart = DEVICE_DT_GET(DT_NODELABEL(parent_uart));

static struct remappr_hello hello = {
	.proto_min = REMAPPR_NODE_PROTO_VERSION,
	.proto_max = REMAPPR_NODE_PROTO_VERSION,
	.port_count = 1,
	.max_baud = 1000000,
	.uid_len = 4,
	.uid = {0xDE, 0xAD, 0xBE, 0xEF},
	.has_cluster = true,
};
static bool alive;
static bool joined;
static int64_t beat_at;
static uint16_t epoch = 0x7000;

static void put(uint8_t type, const uint8_t *payload, uint16_t len)
{
	const struct remappr_ctrl_header h = {
		.len = len, .type = type, .src = 100U, .dst = REMAPPR_CTRL_BROADCAST, .hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	const int n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));

	zassert_true(n > 0);
	zassert_equal(uart_emul_put_rx_data(uart, frame, n), n);
}

static void put_hello(void)
{
	uint8_t payload[REMAPPR_HELLO_WIRE_MAX];
	const int n = remappr_hello_encode(&hello, payload, sizeof(payload));

	zassert_true(n > 0);
	put(REMAPPR_PKT_HELLO, payload, n);
}

static void hear_control(const struct remappr_ctrl_header *h, const uint8_t *payload)
{
	static const uint8_t id[4] = {ID, 0U, 1U, 0U};
	struct remappr_sync_req req;
	struct remappr_fn_report r;
	uint8_t buf[REMAPPR_SYNC_RESP_WIRE];

	switch (h->type) {
	case REMAPPR_PKT_HELLO:
		if (!joined) {
			put(REMAPPR_PKT_NODE_INFO, id, sizeof(id));
		}
		break;
	case REMAPPR_PKT_TIME_SYNC:
		if (remappr_sync_req_decode(payload, h->len, &req) == REMAPPR_NP_OK) {
			/* One clock for both. */
			const struct remappr_sync_resp resp = {
				.t1 = req.t1, .t2 = req.t1, .t3 = req.t1,
			};

			joined = true; /* only a member asks */
			put(REMAPPR_PKT_TIME_SYNC, buf,
			    (uint16_t)remappr_sync_resp_encode(&resp, buf, sizeof(buf)));
		}
		break;
	case REMAPPR_PKT_FN_REPORT:
		zassert_ok(remappr_fn_report_decode(payload, h->len, &r));
		zassert_equal(h->src, ID);
		zassert_true((hello.caps & REMAPPR_NODE_CAP_FN_REPORT) != 0U,
			     "a report the parent does not take");
		parent_got_pad(r.data);
		break;
	default:
		break;
	}
}

static void listen(void)
{
	static uint8_t raw[2048];
	const size_t n = uart_emul_get_tx_data(uart, raw, sizeof(raw));
	size_t start = 0U;

	for (size_t i = 0U; i < n && alive; i++) {
		uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
		struct remappr_ctrl_header h;
		struct remappr_input_event ev;
		const uint8_t *payload;

		if (raw[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start && remappr_input_event_deframe(&raw[start], i - start, &ev) ==
					 REMAPPR_NP_OK) {
			parent_got_input(&ev);
		} else if (i > start && remappr_ctrl_deframe(&raw[start], i - start, scratch,
							     sizeof(scratch), &h, &payload) ==
						REMAPPR_NP_OK) {
			hear_control(&h, payload);
		}
		start = i + 1U;
	}
}

static void live(struct k_work *work)
{
	static const uint8_t config[4];
	const struct remappr_beacon b = {.epoch = epoch, .root = 9};
	uint8_t beacon[REMAPPR_BEACON_WIRE];

	listen();
	if (!alive) {
		return;
	}
	if (k_uptime_get() >= beat_at) {
		beat_at = k_uptime_get() + BEAT_MS;
		if (!joined) {
			put_hello();
		}
		put(REMAPPR_PKT_HEARTBEAT, config, sizeof(config));
		if (IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_ELECTION)) { /* it has won */
			(void)remappr_beacon_encode(&b, beacon, sizeof(beacon));
			put(REMAPPR_PKT_ROLE_ANNOUNCE, beacon, sizeof(beacon));
		}
	}
	(void)k_work_schedule(k_work_delayable_from_work(work), K_MSEC(1));
}

static K_WORK_DELAYABLE_DEFINE(living, live);

void parent_greets(uint32_t caps, uint32_t functions)
{
	hello.caps = caps | REMAPPR_NODE_CAP_CLUSTER_ID;
	hello.function_bits = functions;
	if (alive && joined) {
		put_hello();
		return;
	}
	uart_emul_flush_tx_data(uart); /* said to nobody */
	epoch += 0x10U; /* it wins again over a node that led meanwhile */
	alive = true;
	joined = false;
	beat_at = 0;
	(void)k_work_reschedule(&living, K_NO_WAIT);
}

void parent_gone(void)
{
	alive = false;
	(void)k_work_reschedule(&living, K_NO_WAIT);
}
