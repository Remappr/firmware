/*
 * node_proto per-link TX queue (§11): FIFO order, CONTROL lossless back-pressure,
 * INPUT lossy drop-oldest with a sticky counter, ring wraparound, and the
 * accessor/edge contracts.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/node_proto.h>

/* A fake framed packet tagged by its first byte so pop order is checkable. */
static void mkframe(uint8_t *buf, uint16_t len, uint8_t tag)
{
	for (uint16_t i = 0; i < len; i++) {
		buf[i] = tag;
	}
}

static uint8_t pop_tag(struct remappr_tx_queue *q, enum remappr_tx_class *cls)
{
	uint8_t out[REMAPPR_TX_SLOT_SIZE];
	int n = remappr_tx_queue_pop(q, out, sizeof(out), cls);

	zassert_true(n > 0, "pop returned %d", n);
	return out[0];
}

ZTEST(node_proto_txqueue, test_fifo_order)
{
	struct remappr_tx_slot slots[4];
	struct remappr_tx_queue q;
	uint8_t f[8];

	remappr_tx_queue_init(&q, slots, 4);

	for (uint8_t i = 0; i < 3; i++) {
		mkframe(f, sizeof(f), (uint8_t)(0xA0 + i));
		zassert_equal(remappr_tx_queue_push(&q, f, sizeof(f),
						    REMAPPR_TX_CONTROL),
			      REMAPPR_NP_OK);
	}
	zassert_equal(remappr_tx_queue_count(&q), 3);

	zassert_equal(pop_tag(&q, NULL), 0xA0);
	zassert_equal(pop_tag(&q, NULL), 0xA1);
	zassert_equal(pop_tag(&q, NULL), 0xA2);
	zassert_equal(remappr_tx_queue_count(&q), 0);
}

ZTEST(node_proto_txqueue, test_pop_empty)
{
	struct remappr_tx_slot slots[2];
	struct remappr_tx_queue q;
	uint8_t out[REMAPPR_TX_SLOT_SIZE];

	remappr_tx_queue_init(&q, slots, 2);
	zassert_equal(remappr_tx_queue_pop(&q, out, sizeof(out), NULL),
		      REMAPPR_NP_EEMPTY);
}

ZTEST(node_proto_txqueue, test_control_backpressure)
{
	struct remappr_tx_slot slots[2];
	struct remappr_tx_queue q;
	uint8_t f[4] = {0xC0};

	remappr_tx_queue_init(&q, slots, 2);
	zassert_equal(remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL),
		      REMAPPR_NP_OK);
	zassert_equal(remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL),
		      REMAPPR_NP_OK);
	/* Full -> control is never dropped, caller is back-pressured. */
	zassert_equal(remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL),
		      REMAPPR_NP_EFULL);
	zassert_equal(remappr_tx_queue_count(&q), 2);
	zassert_equal(remappr_tx_queue_input_drops(&q), 0);
}

ZTEST(node_proto_txqueue, test_input_drops_oldest)
{
	struct remappr_tx_slot slots[3];
	struct remappr_tx_queue q;
	uint8_t f[4];
	enum remappr_tx_class cls;

	remappr_tx_queue_init(&q, slots, 3);
	for (uint8_t i = 0; i < 3; i++) {
		mkframe(f, 4, (uint8_t)(0x10 + i)); /* 0x10,0x11,0x12 */
		remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_INPUT);
	}
	/* Overflow with a newer input -> oldest (0x10) is dropped. */
	mkframe(f, 4, 0x13);
	zassert_equal(remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_INPUT),
		      REMAPPR_NP_OK);
	zassert_equal(remappr_tx_queue_input_drops(&q), 1);
	zassert_equal(remappr_tx_queue_count(&q), 3);

	/* Remaining, oldest-first: 0x11, 0x12, 0x13. */
	zassert_equal(pop_tag(&q, &cls), 0x11);
	zassert_equal(cls, REMAPPR_TX_INPUT);
	zassert_equal(pop_tag(&q, &cls), 0x12);
	zassert_equal(pop_tag(&q, &cls), 0x13);
}

ZTEST(node_proto_txqueue, test_input_overflow_preserves_control)
{
	struct remappr_tx_slot slots[3];
	struct remappr_tx_queue q;
	uint8_t f[4];
	enum remappr_tx_class cls;

	remappr_tx_queue_init(&q, slots, 3);
	mkframe(f, 4, 0xC0);
	remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL); /* head */
	mkframe(f, 4, 0x20);
	remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_INPUT);
	mkframe(f, 4, 0x21);
	remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_INPUT);

	/* Full; pushing an input must evict the OLDEST INPUT (0x20), keep 0xC0. */
	mkframe(f, 4, 0x22);
	remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_INPUT);
	zassert_equal(remappr_tx_queue_input_drops(&q), 1);

	zassert_equal(pop_tag(&q, &cls), 0xC0);
	zassert_equal(cls, REMAPPR_TX_CONTROL, "control must survive input overflow");
	zassert_equal(pop_tag(&q, &cls), 0x21);
	zassert_equal(pop_tag(&q, &cls), 0x22);
}

ZTEST(node_proto_txqueue, test_input_dropped_when_only_control_queued)
{
	struct remappr_tx_slot slots[2];
	struct remappr_tx_queue q;
	uint8_t f[4];

	remappr_tx_queue_init(&q, slots, 2);
	mkframe(f, 4, 0xC0);
	remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL);
	mkframe(f, 4, 0xC1);
	remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL);

	/* No input to evict -> the new input itself is dropped, control intact. */
	mkframe(f, 4, 0x30);
	zassert_equal(remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_INPUT),
		      REMAPPR_NP_OK);
	zassert_equal(remappr_tx_queue_input_drops(&q), 1);
	zassert_equal(remappr_tx_queue_count(&q), 2);
	zassert_equal(pop_tag(&q, NULL), 0xC0);
	zassert_equal(pop_tag(&q, NULL), 0xC1);
}

ZTEST(node_proto_txqueue, test_ring_wraparound)
{
	struct remappr_tx_slot slots[3];
	struct remappr_tx_queue q;
	uint8_t f[4];

	remappr_tx_queue_init(&q, slots, 3);
	for (uint8_t i = 0; i < 3; i++) {
		mkframe(f, 4, (uint8_t)(0x40 + i));
		remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL);
	}

	/* Steady-state pop+push churn forces head/tail to wrap many times while
	 * FIFO identity must hold. */
	uint8_t expect = 0x40;
	uint8_t next_push = 0x43;

	for (int i = 0; i < 30; i++) {
		zassert_equal(pop_tag(&q, NULL), expect++);
		mkframe(f, 4, next_push++);
		zassert_equal(remappr_tx_queue_push(&q, f, 4, REMAPPR_TX_CONTROL),
			      REMAPPR_NP_OK);
		zassert_equal(remappr_tx_queue_count(&q), 3);
	}

	/* Drain the final three in order. */
	zassert_equal(pop_tag(&q, NULL), expect++);
	zassert_equal(pop_tag(&q, NULL), expect++);
	zassert_equal(pop_tag(&q, NULL), expect);
}

ZTEST(node_proto_txqueue, test_push_rejects_bad_len)
{
	struct remappr_tx_slot slots[2];
	struct remappr_tx_queue q;
	uint8_t f[4] = {0};

	remappr_tx_queue_init(&q, slots, 2);
	zassert_equal(remappr_tx_queue_push(&q, f, 0, REMAPPR_TX_INPUT),
		      REMAPPR_NP_EINVAL);
}

ZTEST(node_proto_txqueue, test_pop_enospc)
{
	struct remappr_tx_slot slots[2];
	struct remappr_tx_queue q;
	uint8_t f[8] = {0xAB};
	uint8_t tiny[4];

	remappr_tx_queue_init(&q, slots, 2);
	remappr_tx_queue_push(&q, f, 8, REMAPPR_TX_CONTROL);
	zassert_equal(remappr_tx_queue_pop(&q, tiny, sizeof(tiny), NULL),
		      REMAPPR_NP_ENOSPC);
	/* A failed pop must not consume the entry. */
	zassert_equal(remappr_tx_queue_count(&q), 1);
}

ZTEST_SUITE(node_proto_txqueue, NULL, NULL, NULL, NULL, NULL);
