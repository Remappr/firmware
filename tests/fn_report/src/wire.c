/* The modelled wires (wire.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/byte_order.h>
#include <remappr/node_bus.h>
#include <remappr/node_route.h>
#include <remappr/node_timesync.h>
#include <remappr/function.h>
#include <remappr/power_svc.h>

#include "node_bus_internal.h"
#include "wire.h"

struct sent wire_log[1024];
volatile size_t wire_count;
uint32_t wire_us_per_byte = 10U;

static bool peer_alive[PORTS];
bool peer_deaf[PORTS];
uint8_t peer_knows[PORTS];

/* The peer on @p port got a HELLO of ours. */
static void peer_hears(int port, const struct sent *s)
{
	struct remappr_hello hello;

	if (peer_deaf[port] || remappr_hello_decode(s->pl, s->h.len, &hello) != REMAPPR_NP_OK) {
		return;
	}
	peer_knows[port] = 0U;
	if (hello.caps & REMAPPR_NODE_CAP_FN_REPORT) {
		peer_knows[port] = REMAPPR_NODE_HB_FLAG_FN_REPORT |
				   ((hello.function_bits & REMAPPR_FN_GAMEPAD)
					    ? REMAPPR_NODE_HB_FLAG_FN_GAMEPAD : 0U);
	}
}

static void sent_done(struct k_timer *t)
{
	struct nb_port *p = k_timer_user_data_get(t);

	K_SPINLOCK(&p->tx_lock) {
		p->tx_busy = false;
	}
	k_sem_give(&nb_wake);
}
static struct k_timer done[PORTS];

static int wire_tx_start(struct nb_port *p, size_t len)
{
	struct k_timer *t = &done[p - nb_ports];
	uint8_t rec[REMAPPR_CTRL_RECORD_MAX];
	const int n = remappr_cobs_decode(p->tx_active, len - 1U, rec, sizeof(rec));

	zassert_true(n > 0, "a broken frame was sent");
	if (wire_count < ARRAY_SIZE(wire_log)) {
		struct sent *s = &wire_log[wire_count];
		const uint8_t *pl;

		*s = (struct sent){.port = (uint8_t)(p - nb_ports),
				   .at_us = remappr_node_bus_ts_now()};
		s->input = n == REMAPPR_INPUT_EVENT_LEN + 1;
		if (s->input) {
			zassert_ok(remappr_input_event_decode(rec, &s->ev));
		} else {
			zassert_ok(remappr_ctrl_parse_record(rec, (size_t)n, &s->h, &pl));
			memcpy(s->pl, pl, s->h.len);
			if (s->h.type == REMAPPR_PKT_HELLO) {
				peer_hears(s->port, s);
			}
		}
		wire_count++;
	}
	k_timer_start(t, K_USEC(len * wire_us_per_byte), K_NO_WAIT);
	return 0;
}

static const struct remappr_clink_ops wire_ops = {.tx_start = wire_tx_start};

void wire_clear(void)
{
	wire_count = 0U;
}

const struct sent *wire_nth(int port, uint8_t type, size_t n)
{
	for (size_t i = 0; i < wire_count; i++) {
		const struct sent *s = &wire_log[i];

		if (s->port == port && !s->input && s->h.type == type && n-- == 0U) {
			return s;
		}
	}
	return NULL;
}

size_t wire_times(int port, uint8_t type)
{
	size_t n = 0;

	while (wire_nth(port, type, n) != NULL) {
		n++;
	}
	return n;
}

static void rx_bytes(int port, const uint8_t *frame, int n)
{
	zassert_true(n > 0, "peer frame build failed (%d)", n);
	zassert_equal(ring_buf_put(&nb_ports[port].rx_rb, frame, (uint32_t)n), (uint32_t)n,
		      "the test sent more at once than a port takes");
	k_sem_give(&nb_wake);
}

void rx_header(int port, const struct remappr_ctrl_header *h, const void *pl)
{
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];

	rx_bytes(port, frame, remappr_ctrl_frame(h, pl, frame, sizeof(frame)));
}

void rx_control(int port, uint8_t type, uint16_t src, const void *pl, uint16_t len)
{
	const struct remappr_ctrl_header h = {
		.len = len, .type = type, .src = src, .dst = REMAPPR_CTRL_BROADCAST,
		.hop_limit = (type == REMAPPR_PKT_FN_REPORT) ? 0U : 8U,
	};

	rx_header(port, &h, pl);
}

void rx_key(int port, uint8_t src, uint16_t usage, bool pressed)
{
	const struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY, .pressed = pressed, .src = src, .input_id = usage,
	};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];

	rx_bytes(port, frame, remappr_input_event_frame(&ev, frame, sizeof(frame)));
}

void rx_hello(int port, uint32_t caps, uint32_t functions)
{
	const struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION, .proto_max = REMAPPR_NODE_PROTO_VERSION,
		.caps = caps | REMAPPR_NODE_CAP_CLUSTER_ID | REMAPPR_NODE_CAP_ROLE_STATUS,
		.port_count = 1, .max_baud = 1000000,
		.uid_len = 4, .uid = {0xDE, 0xAD, 0xBE, (uint8_t)port},
		.has_cluster = true, .function_bits = functions,
	};
	uint8_t pl[REMAPPR_HELLO_WIRE_MAX];
	const int n = remappr_hello_encode(&hello, pl, sizeof(pl));

	zassert_true(n > 0);
	rx_control(port, REMAPPR_PKT_HELLO, 0, pl, (uint16_t)n);
}

void rx_heartbeat(int port, uint32_t version, uint32_t crc)
{
	uint8_t hb[8 + REMAPPR_NODE_HB_STATUS_TAIL_LEN] = {[11] = peer_knows[port]};

	wr_u32(&hb[0], version);
	wr_u32(&hb[4], crc);
	rx_control(port, REMAPPR_PKT_HEARTBEAT, 0, hb, sizeof(hb));
}

bool gone_idle(void)
{
	if (!IS_ENABLED(CONFIG_REMAPPR_POWER)) {
		return false;
	}
	return remappr_power_svc_level() != REMAPPR_POWER_ACTIVE;
}

void run_ms(uint32_t ms)
{
	for (; ms > 0U; ms -= MIN(ms, 100U)) {
		for (int i = 0; i < PORTS; i++) {
			if (peer_alive[i]) {
				rx_heartbeat(i, 0U, 0U);
			}
		}
		k_sleep(K_MSEC(MIN(ms, 100U)));
	}
}

void leave(int port)
{
	peer_alive[port] = false;
	peer_deaf[port] = false;
	remappr_node_bus_set_detect((uint8_t)port, false);
	k_sleep(K_MSEC(30));
}

void join_parent(uint32_t caps, uint32_t functions, uint16_t id)
{
	const uint8_t assign[4] = {(uint8_t)id, (uint8_t)(id >> 8), 1, 0};
	struct remappr_sync_req req;
	uint8_t buf[REMAPPR_SYNC_RESP_WIRE];

	remappr_node_bus_set_detect(UP, true);
	peer_alive[UP] = true;
	rx_hello(UP, caps, functions);
	k_sleep(K_MSEC(30));
	wire_clear();
	rx_control(UP, REMAPPR_PKT_NODE_INFO, 0, assign, sizeof(assign));
	k_sleep(K_MSEC(20));

	const struct sent *s = wire_nth(UP, REMAPPR_PKT_TIME_SYNC, 0);

	zassert_not_null(s, "no SYNC_REQ");
	zassert_ok(remappr_sync_req_decode(s->pl, s->h.len, &req));

	const struct remappr_sync_resp resp = {.t1 = req.t1, .t2 = req.t1, .t3 = req.t1};

	rx_control(UP, REMAPPR_PKT_TIME_SYNC, 0, buf,
		   (uint16_t)remappr_sync_resp_encode(&resp, buf, sizeof(buf)));
	k_sleep(K_MSEC(20));
	zassert_true(remappr_node_bus_port_ready(UP), "not joined");
}

uint16_t join_child(int port, uint32_t caps, uint16_t grant)
{
	const struct sent *s;

	leave(port);
	remappr_node_bus_set_detect((uint8_t)port, true);
	k_sleep(K_MSEC(60));
	wire_clear();
	rx_hello(port, caps, 0U);
	k_sleep(K_MSEC(20));
	if (grant != 0U) {
		struct remappr_route_update r;
		uint8_t pl[REMAPPR_ROUTE_WIRE_MAX];

		s = wire_nth(UP, REMAPPR_PKT_ROUTE_UPDATE, 0);
		zassert_not_null(s, "the relay asked for no short-id");
		zassert_ok(remappr_route_decode(s->pl, s->h.len, &r));
		r.kind = REMAPPR_ROUTE_GRANT;
		r.short_id = grant;
		rx_control(UP, REMAPPR_PKT_ROUTE_UPDATE, 0, pl,
			   (uint16_t)remappr_route_encode(&r, pl, sizeof(pl)));
		k_sleep(K_MSEC(20));
	}
	s = wire_nth(port, REMAPPR_PKT_NODE_INFO, 0);
	zassert_not_null(s, "the child got no short-id");

	const uint16_t id = rd_u16(s->pl);

	rx_control(port, REMAPPR_PKT_TIME_SYNC, id, (uint8_t[4]){0}, 4);
	k_sleep(K_MSEC(20));
	peer_alive[port] = true;
	rx_heartbeat(port, 0U, 0U);
	k_sleep(K_MSEC(20));
	zassert_true(remappr_node_bus_port_ready((uint8_t)port), "the child did not join");
	return id;
}

struct pad pad(uint32_t buttons, int16_t x)
{
	struct pad p = {.b = {[4] = 8U}};

	wr_u32(&p.b[0], buttons);
	wr_u16(&p.b[5], (uint16_t)x);
	return p;
}

void rx_pad(int port, uint16_t src, const struct pad *p)
{
	const struct remappr_fn_report r = {
		.fn = REMAPPR_FN_REPORT_GAMEPAD, .len = sizeof(p->b), .data = p->b,
	};
	uint8_t pl[REMAPPR_FN_REPORT_WIRE_MAX];

	rx_control(port, REMAPPR_PKT_FN_REPORT, src, pl,
		   (uint16_t)remappr_fn_report_encode(&r, pl, sizeof(pl)));
}

uint32_t hello_caps(int port, uint32_t *functions)
{
	const size_t n = wire_times(port, REMAPPR_PKT_HELLO);
	struct remappr_hello hello;

	zassert_true(n > 0U, "no HELLO on port %d", port);

	const struct sent *s = wire_nth(port, REMAPPR_PKT_HELLO, n - 1U);

	zassert_ok(remappr_hello_decode(s->pl, s->h.len, &hello));
	if (functions != NULL) {
		*functions = hello.function_bits;
	}
	return hello.caps;
}

void *wire_setup(void)
{
#if defined(CONFIG_REMAPPR_POWER)
	zassert_ok(remappr_power_svc_start());
#endif
	zassert_ok(remappr_node_bus_init());
	zassert_equal(remappr_node_bus_port_count(), PORTS);
	for (int i = 0; i < PORTS; i++) {
		if (nb_ports[i].link != &wire_ops) { /* a second suite starts over */
			nb_ports[i].link->rx_stop(&nb_ports[i]);
			nb_ports[i].link = &wire_ops;
			k_timer_init(&done[i], sent_done, NULL);
			k_timer_user_data_set(&done[i], &nb_ports[i]);
		}
		remappr_node_bus_set_detect((uint8_t)i, false);
	}
	k_sleep(K_MSEC(50));
	return NULL;
}
