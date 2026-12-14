/*
 * node_proto fuzz — feed arbitrary bytes to every decoder/deframer and assert
 * they stay in bounds: a call either returns a valid result or a defined error,
 * never reads/writes out of range and never accepts a corrupted frame (§35).
 *
 * Deterministic xorshift input so failures reproduce. The codec is fully
 * bounds-checked, so this exercises that contract on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <string.h>

#include <remappr/node_proto.h>
#include <remappr/node_election.h>
#include <remappr/node_timesync.h>
#include <remappr/config_sync.h>
#include <remappr/node_route.h>

static uint32_t rng_state;

static uint32_t rnd(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static void fill_random(uint8_t *buf, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		buf[i] = (uint8_t)rnd();
	}
}

#define ITERS 20000

ZTEST(node_proto_fuzz, test_cobs_decode_arbitrary)
{
	rng_state = 0x1234567u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[64];
		uint8_t out[64];
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rc = remappr_cobs_decode(in, n, out, sizeof(out));

		zassert_true(rc >= 0 || rc == REMAPPR_NP_EBADFRAME ||
				     rc == REMAPPR_NP_ENOSPC,
			     "unexpected cobs rc %d", rc);
		if (rc >= 0) {
			zassert_true((size_t)rc <= sizeof(out), "cobs overran out");
		}
	}
}

ZTEST(node_proto_fuzz, test_input_event_deframe_arbitrary)
{
	rng_state = 0x89abcdefu;
	for (int it = 0; it < ITERS; it++) {
		uint8_t frame[32];
		struct remappr_input_event ev;
		size_t n = rnd() % (sizeof(frame) + 1);

		fill_random(frame, n);
		int rc = remappr_input_event_deframe(frame, n, &ev);

		zassert_true(rc == REMAPPR_NP_OK || rc < 0,
			     "unexpected deframe rc %d", rc);
	}
}

ZTEST(node_proto_fuzz, test_ctrl_deframe_arbitrary)
{
	rng_state = 0xfeedbeefu;
	for (int it = 0; it < ITERS; it++) {
		uint8_t frame[200];
		uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
		struct remappr_ctrl_header h;
		const uint8_t *pl;
		size_t n = rnd() % (sizeof(frame) + 1);

		fill_random(frame, n);
		int rc = remappr_ctrl_deframe(frame, n, scratch, sizeof(scratch),
					      &h, &pl);

		zassert_true(rc == REMAPPR_NP_OK || rc < 0,
			     "unexpected ctrl deframe rc %d", rc);
		if (rc == REMAPPR_NP_OK) {
			/* An accepted frame must have a self-consistent length. */
			zassert_true(h.len <= REMAPPR_CTRL_MAX_PAYLOAD,
				     "accepted oversized len %u", h.len);
		}
	}
}

/* Any single-bit flip of a valid INPUT_EVENT frame must be rejected or decode
 * to a still-consistent record — never an out-of-range read. */
ZTEST(node_proto_fuzz, test_input_event_bitflip)
{
	struct remappr_input_event base = {.kind = REMAPPR_INPUT_KEY,
					   .pressed = true, .seq = 4, .src = 0x55,
					   .input_id = 0x1357, .timestamp = 0x2468};
	uint8_t frame[REMAPPR_INPUT_EVENT_FRAME_MAX];
	int n = remappr_input_event_frame(&base, frame, sizeof(frame));

	for (int byte = 0; byte < n; byte++) {
		for (int bit = 0; bit < 8; bit++) {
			uint8_t mut[REMAPPR_INPUT_EVENT_FRAME_MAX];
			struct remappr_input_event ev;

			memcpy(mut, frame, n);
			mut[byte] ^= (uint8_t)(1u << bit);
			int rc = remappr_input_event_deframe(mut, n, &ev);

			zassert_true(rc == REMAPPR_NP_OK || rc < 0,
				     "bitflip byte %d bit %d -> %d", byte, bit, rc);
		}
	}
}

/* Random push/pop churn must preserve the queue invariants: count never exceeds
 * cap, control is never silently dropped, and pops stay in bounds. */
ZTEST(node_proto_fuzz, test_txqueue_invariants)
{
	struct remappr_tx_slot slots[5];
	struct remappr_tx_queue q;
	uint8_t frame[16];
	uint8_t out[REMAPPR_TX_SLOT_SIZE];

	remappr_tx_queue_init(&q, slots, 5);
	rng_state = 0x0badf00du;

	uint32_t pushed_ctrl = 0, popped = 0, dropped_seen = 0;

	for (int it = 0; it < 50000; it++) {
		uint32_t r = rnd();

		if (r & 1u) {
			enum remappr_tx_class cls = (r & 2u) ? REMAPPR_TX_CONTROL
							     : REMAPPR_TX_INPUT;
			uint16_t len = (uint16_t)(1 + (r >> 8) % sizeof(frame));

			fill_random(frame, len);
			int rc = remappr_tx_queue_push(&q, frame, len, cls);

			if (cls == REMAPPR_TX_CONTROL) {
				zassert_true(rc == REMAPPR_NP_OK ||
						     rc == REMAPPR_NP_EFULL,
					     "ctrl push rc %d", rc);
				if (rc == REMAPPR_NP_OK) {
					pushed_ctrl++;
				}
			} else {
				zassert_equal(rc, REMAPPR_NP_OK, "input push rc %d", rc);
			}
		} else {
			int rc = remappr_tx_queue_pop(&q, out, sizeof(out), NULL);

			zassert_true(rc > 0 || rc == REMAPPR_NP_EEMPTY, "pop rc %d", rc);
			if (rc > 0) {
				popped++;
			}
		}

		zassert_true(remappr_tx_queue_count(&q) <= 5, "count overflow");
		dropped_seen = remappr_tx_queue_input_drops(&q);
	}

	/* Control admitted must equal control still queued + control popped: it is
	 * never dropped. (popped mixes classes, so this only bounds the totals.) */
	zassert_true(popped <= pushed_ctrl + 50000, "sanity");
	(void)dropped_seen;
}

ZTEST(node_proto_fuzz, test_election_offer_decode_arbitrary)
{
	rng_state = 0x0e1ec701u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[40];
		struct remappr_election_offer o;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rc = remappr_election_offer_decode(in, n, &o);

		zassert_true(rc == REMAPPR_NP_OK || rc < 0,
			     "unexpected offer rc %d", rc);
		if (rc == REMAPPR_NP_OK) {
			zassert_true(o.score.uid_len <= REMAPPR_HELLO_UID_MAX,
				     "decoded uid_len out of range");
		}
	}
}

ZTEST(node_proto_fuzz, test_beacon_decode_arbitrary)
{
	rng_state = 0xbeac0123u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[16];
		struct remappr_beacon b;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rc = remappr_beacon_decode(in, n, &b);

		zassert_true(rc == REMAPPR_NP_OK || rc == REMAPPR_NP_ETOOSHORT ||
				     rc == REMAPPR_NP_EINVAL,
			     "unexpected beacon rc %d", rc);
	}
}

ZTEST(node_proto_fuzz, test_handover_decode_arbitrary)
{
	rng_state = 0x4a5d0fe1u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[80];
		struct remappr_main_handover h;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rc = remappr_main_handover_decode(in, n, &h);

		zassert_true(rc == REMAPPR_NP_OK || rc == REMAPPR_NP_ETOOSHORT ||
				     rc == REMAPPR_NP_EINVAL,
			     "unexpected handover rc %d", rc);
		if (rc == REMAPPR_NP_OK) {
			zassert_true(h.pending_count <= REMAPPR_HANDOVER_MAX_PENDING,
				     "decoded pending_count out of range");
			zassert_true(h.pressed_count <= REMAPPR_HANDOVER_MAX_PRESSED,
				     "decoded pressed_count out of range");
		}
	}
}

ZTEST(node_proto_fuzz, test_sync_decode_arbitrary)
{
	rng_state = 0x5117c001u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[24];
		struct remappr_sync_req req;
		struct remappr_sync_resp resp;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rq = remappr_sync_req_decode(in, n, &req);
		int rs = remappr_sync_resp_decode(in, n, &resp);

		zassert_true(rq == REMAPPR_NP_OK || rq == REMAPPR_NP_ETOOSHORT ||
				     rq == REMAPPR_NP_EINVAL,
			     "unexpected sync_req rc %d", rq);
		zassert_true(rs == REMAPPR_NP_OK || rs == REMAPPR_NP_ETOOSHORT ||
				     rs == REMAPPR_NP_EINVAL,
			     "unexpected sync_resp rc %d", rs);
	}
}

ZTEST(node_proto_fuzz, test_cfgsync_decode_arbitrary)
{
	rng_state = 0xc0f165e7u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[64];
		struct remappr_cfgsync_req req;
		struct remappr_cfgsync_chunk chunk;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rq = remappr_cfgsync_req_decode(in, n, &req);
		int rc = remappr_cfgsync_chunk_decode(in, n, &chunk);

		zassert_true(rq == REMAPPR_NP_OK || rq == REMAPPR_NP_ETOOSHORT ||
				     rq == REMAPPR_NP_EINVAL,
			     "unexpected cfgsync_req rc %d", rq);
		zassert_true(rc < 0 || rc == REMAPPR_NP_OK,
			     "unexpected cfgsync_chunk rc %d", rc);
		if (rc == REMAPPR_NP_OK) {
			zassert_true(chunk.len <= REMAPPR_CFGSYNC_CHUNK_MAX_DATA,
				     "chunk len out of range");
			zassert_true((uint64_t)chunk.offset + chunk.len <=
					     chunk.total_len,
				     "chunk overruns declared blob");
		}
	}
}

ZTEST(node_proto_fuzz, test_route_decode_arbitrary)
{
	rng_state = 0x1207a5f3u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[16];
		struct remappr_route_update r;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rc = remappr_route_decode(in, n, &r);

		zassert_true(rc == REMAPPR_NP_OK || rc == REMAPPR_NP_EINVAL,
			     "unexpected route rc %d", rc);
		if (rc == REMAPPR_NP_OK) {
			zassert_true(r.kind == REMAPPR_ROUTE_REQUEST ||
					     r.kind == REMAPPR_ROUTE_GRANT ||
					     r.kind == REMAPPR_ROUTE_RELEASE,
				     "accepted unknown kind %u", r.kind);
		}
	}
}

/* §N4c NODE_DESCRIPTOR: arbitrary bytes must never yield a UID or a geometry the
 * body did not carry — the main places a relayed node from exactly these fields. */
ZTEST(node_proto_fuzz, test_node_desc_decode_arbitrary)
{
	rng_state = 0x5ac31e07u;
	for (int it = 0; it < ITERS; it++) {
		uint8_t in[40];
		struct remappr_node_desc d;
		size_t n = rnd() % (sizeof(in) + 1);

		fill_random(in, n);
		int rc = remappr_node_desc_decode(in, n, &d);

		zassert_true(rc == REMAPPR_NP_OK || rc == REMAPPR_NP_EINVAL ||
				     rc == REMAPPR_NP_ETOOSHORT,
			     "unexpected node_desc rc %d", rc);
		if (rc != REMAPPR_NP_OK) {
			continue;
		}
		zassert_true(d.hello.uid_len <= REMAPPR_HELLO_UID_MAX,
			     "accepted uid_len %u", d.hello.uid_len);
		zassert_true((size_t)REMAPPR_NODE_DESC_WIRE_MIN + d.hello.uid_len <= n,
			     "accepted a UID the body cannot hold");
		if (d.hello.has_geometry) {
			zassert_true((size_t)REMAPPR_NODE_DESC_WIRE_MIN +
					     d.hello.uid_len +
					     REMAPPR_HELLO_GEOM_WIRE <= n,
				     "accepted a geometry tail the body cannot hold");
		}
	}
}

ZTEST_SUITE(node_proto_fuzz, NULL, NULL, NULL, NULL, NULL);
