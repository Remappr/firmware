/*
 * The cluster's members (trace.h): each one is the far end of an emulated UART of
 * the node's real node bus, and speaks in the frames a follower sends.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

#include <remappr/function.h>
#include <remappr/node_bus.h>
#include <remappr/node_election.h>
#include <remappr/node_proto.h>

#include "trace.h"
#include "trace_internal.h"

#define BEAT_MS (CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS / 4)

static struct member {
	const struct device *uart;
	uint16_t id; /* the short id the node gave it, 0 = none */
	bool asked;  /* the node greeted it since it last answered */
	bool alive;
	uint32_t caps; /* what the node's greeting offers */
#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	uint8_t pad[REMAPPR_FN_REPORT_GAMEPAD_LEN]; /* what its gamepad holds */
	uint32_t repeat_ms;
	uint8_t seq;
	uint8_t knows; /* the node's answer, for its heartbeat */
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	struct member_inputs has; /* no keys: it sends usages */
	bool usages;              /* what the node last asked it for */
#endif
} members[] = {
	{.uart = DEVICE_DT_GET(DT_NODELABEL(member_uart0))},
	{.uart = DEVICE_DT_GET(DT_NODELABEL(member_uart1))},
};
static bool rival; /* another coordinator announces itself */

static void put_control(struct member *m, uint8_t type, const uint8_t *payload, uint16_t len)
{
	const struct remappr_ctrl_header h = {
		.len = len,
		.type = type,
		.src = (uint16_t)(100U + (m - members)),
		.dst = REMAPPR_CTRL_BROADCAST,
		.hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	const int n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));

	zassert_true(n > 0);
	zassert_equal(uart_emul_put_rx_data(m->uart, frame, n), n);
}

/* The node's greeting says what it takes from a member, such as its positions. */
static void hear_mode(struct member *m, const uint8_t *payload, uint16_t len)
{
	struct remappr_hello hello;

	zassert_equal(remappr_hello_decode(payload, len, &hello), REMAPPR_NP_OK);
	m->caps = hello.caps;
#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	m->knows = 0U;
	if (hello.caps & REMAPPR_NODE_CAP_FN_REPORT) {
		m->knows = REMAPPR_NODE_HB_FLAG_FN_REPORT |
			   ((hello.function_bits & REMAPPR_FN_GAMEPAD)
				    ? REMAPPR_NODE_HB_FLAG_FN_GAMEPAD : 0U);
	}
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	const bool usages = (hello.caps & REMAPPR_NODE_CAP_POSITION) == 0U;

	if (m->has.rows != 0U && usages != m->usages) {
		trace_rec("node asks member %u for %s", (unsigned int)(m - members),
			  usages ? "usages" : "positions");
	}
	m->usages = usages;
#endif
}

uint32_t member_hears_caps(unsigned int member)
{
	return members[member].caps;
}

/* What the node sent it: only its greeting and the id it grants matter. */
static void listen(struct member *m)
{
	uint8_t raw[2048];
	const size_t n = uart_emul_get_tx_data(m->uart, raw, sizeof(raw));
	size_t start = 0U;

	for (size_t i = 0U; i < n; i++) {
		uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
		struct remappr_ctrl_header h;
		const uint8_t *payload;

		if (raw[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start && remappr_ctrl_deframe(&raw[start], i - start, scratch, sizeof(scratch),
						      &h, &payload) == REMAPPR_NP_OK) {
			if (h.type == REMAPPR_PKT_HELLO) {
				m->asked = true;
				hear_mode(m, payload, h.len);
			} else if (h.type == REMAPPR_PKT_NODE_INFO) {
				m->id = sys_get_le16(payload);
			}
		}
		start = i + 1U;
	}
}

static void put_hello(struct member *m)
{
	struct remappr_hello hello = {
		.proto_min = REMAPPR_NODE_PROTO_VERSION,
		.proto_max = REMAPPR_NODE_PROTO_VERSION,
		.port_count = 1,
		.max_baud = 1000000,
		.uid_len = 4,
		.uid = {0xDE, 0xAD, 0xBE, (uint8_t)(m - members)},
	};
	uint8_t payload[REMAPPR_CTRL_MAX_PAYLOAD];
	int n;

#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	hello.caps = REMAPPR_NODE_CAP_FN_REPORT | REMAPPR_NODE_CAP_ROLE_STATUS;
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	if (m->has.rows != 0U) {
		hello.caps = REMAPPR_NODE_CAP_POSITION | REMAPPR_NODE_CAP_GEOMETRY |
			     REMAPPR_NODE_CAP_SLIDERS | REMAPPR_NODE_CAP_SIDE;
		hello.uid_len = 8U;
		hello.has_geometry = true;
		hello.rows = m->has.rows;
		hello.cols = m->has.cols;
		hello.encoder_count = m->has.encoders;
		hello.has_sliders = true;
		hello.slider_count = m->has.sliders;
		hello.has_side = true;
		hello.side = m->has.side;
	}
#endif
	n = remappr_hello_encode(&hello, payload, sizeof(payload));

	zassert_true(n > 0);
	put_control(m, REMAPPR_PKT_HELLO, payload, n);
}

#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
#define REPEAT_MS 250U /* as the bus of a real member does */

static void put_pad(struct member *m)
{
	const struct remappr_fn_report r = {.fn = REMAPPR_FN_REPORT_GAMEPAD, .seq = m->seq++,
					    .len = sizeof(m->pad), .data = m->pad};
	const struct remappr_ctrl_header h = {.len = REMAPPR_FN_REPORT_WIRE_MAX,
					      .type = REMAPPR_PKT_FN_REPORT, .src = m->id,
					      .dst = REMAPPR_CTRL_BROADCAST};
	uint8_t payload[REMAPPR_FN_REPORT_WIRE_MAX];
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];

	zassert_equal(remappr_fn_report_encode(&r, payload, sizeof(payload)), sizeof(payload));

	const int n = remappr_ctrl_frame(&h, payload, frame, sizeof(frame));

	zassert_true(n > 0);
	zassert_equal(uart_emul_put_rx_data(m->uart, frame, n), n);
	m->repeat_ms = k_uptime_get_32();
}

static bool holds_pad(const struct member *m)
{
	static const uint8_t unset[REMAPPR_FN_REPORT_GAMEPAD_LEN];

	return m->id != 0U && memcmp(m->pad, unset, sizeof(unset)) != 0 &&
	       !remappr_fn_report_gamepad_at_rest(m->pad);
}

void member_pad(unsigned int member, uint32_t buttons, uint8_t hat, int16_t x, int16_t y)
{
	struct member *const m = &members[member];

	trace_rec("> member %u gamepad buttons %x hat %u axes %d %d", member, buttons, hat, x, y);
	memset(m->pad, 0, sizeof(m->pad));
	sys_put_le32(buttons, &m->pad[0]);
	m->pad[4] = hat;
	sys_put_le16((uint16_t)x, &m->pad[5]);
	sys_put_le16((uint16_t)y, &m->pad[7]);
	put_pad(m);
}
#endif

static void beat(struct k_work *work)
{
#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
	uint8_t config[4 + REMAPPR_NODE_HB_STATUS_TAIL_LEN] = {0};
#else
	static const uint8_t config[4];
#endif

	ARRAY_FOR_EACH_PTR(members, m) {
		listen(m);
		if (m->alive) {
#if defined(CONFIG_REMAPPR_NODE_BUS_FN_REPORT)
			config[7] = m->knows;
			if (holds_pad(m) && k_uptime_get_32() - m->repeat_ms >= REPEAT_MS) {
				put_pad(m);
			}
#endif
			put_control(m, REMAPPR_PKT_HEARTBEAT, config, sizeof(config));
		}
	}
	if (rival) {
		const struct remappr_beacon b = {.epoch = 0x7000, .root = 9};
		uint8_t payload[REMAPPR_BEACON_WIRE];

		(void)remappr_beacon_encode(&b, payload, sizeof(payload));
		put_control(&members[0], REMAPPR_PKT_ROLE_ANNOUNCE, payload, sizeof(payload));
	}
	(void)k_work_schedule(k_work_delayable_from_work(work), K_MSEC(BEAT_MS));
}

static K_WORK_DELAYABLE_DEFINE(beating, beat);

/* Plug the member in, whether it left or was never there. */
void member_join_quietly(unsigned int member)
{
	static const uint8_t sync_req[4];
	struct member *const m = &members[member];
	const uint8_t port = member;

	zassert_ok(remappr_node_bus_set_detect(port, false));
	k_msleep(CONFIG_REMAPPR_NODE_BUS_DEBOUNCE_MS * 3);
	listen(m);
	m->id = 0U;
	m->asked = false;
	zassert_ok(remappr_node_bus_set_detect(port, true));
	for (int i = 0; i < 100 && m->id == 0U; i++) {
		k_msleep(5);
		listen(m);
		if (m->asked) {
			m->asked = false;
			put_hello(m);
		}
	}
	zassert_not_equal(m->id, 0U, "the node gave member %u no id", member);
	put_control(m, REMAPPR_PKT_TIME_SYNC, sync_req, sizeof(sync_req));
	k_msleep(5);
	m->alive = true;
	(void)k_work_reschedule(&beating, K_NO_WAIT);
	k_msleep(5);
	zassert_true(remappr_node_bus_port_ready(port), "member %u did not join", member);
}

void member_join(unsigned int member)
{
	trace_rec("> member %u is plugged in", member);
	member_join_quietly(member);
	trace_settle();
}

void member_unplug(unsigned int member)
{
	trace_rec("> member %u is unplugged", member);
	members[member].alive = false;
	zassert_ok(remappr_node_bus_set_detect(member, false));
}

void member_silent(unsigned int member)
{
	trace_rec("> member %u falls silent", member);
	members[member].alive = false;
}

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
void member_has(unsigned int member, struct member_inputs has)
{
	trace_rec("> member %u: %u x %u keys, %u encoders, %u sliders, side %u", member, has.rows,
		  has.cols, has.encoders, has.sliders, has.side);
	members[member].has = has;
}
#endif

void member_sends(unsigned int member, uint8_t kind, uint16_t id, bool pressed, uint32_t age_ms)
{
	struct member *const m = &members[member];
	const struct remappr_input_event ev = {
		.kind = kind,
		.pressed = pressed,
		.src = (uint8_t)m->id,
		.input_id = id,
		/* 16 us units of the coordinator's clock, which a member shares */
		.timestamp = (age_ms == 0U)
				     ? 0U
				     : (uint16_t)((remappr_node_bus_cluster_now_us() -
						   age_ms * 1000U) / 16U) | 1U,
	};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	const int n = remappr_input_event_frame(&ev, frame, sizeof(frame));

	zassert_true(n > 0);
	zassert_equal(uart_emul_put_rx_data(m->uart, frame, n), n);
}

void member_lists_held(unsigned int member, const uint8_t *usages, uint8_t count)
{
	struct member *const m = &members[member];
	uint8_t payload[1 + 16 * 3];

	zassert_true(count <= 16U);
	payload[0] = count;
	for (uint8_t i = 0U; i < count; i++) {
		payload[1 + i * 3] = (uint8_t)m->id;
		sys_put_le16(usages[i], &payload[2 + i * 3]);
	}
	trace_rec("> member %u says it holds %u keys", member, count);
	put_control(m, REMAPPR_PKT_STATE_SNAPSHOT, payload, 1U + count * 3U);
}

void rival_coordinator(bool present)
{
	trace_rec("> another coordinator %s", present ? "takes over" : "is gone");
	rival = present;
	(void)k_work_reschedule(&beating, K_NO_WAIT);
	trace_settle();
	zassert_equal(remappr_node_bus_is_main(), !present);
}
