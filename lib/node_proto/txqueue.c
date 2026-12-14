/*
 * Remappr per-link TX queue (see lib/node_proto/include/remappr/node_proto.h, §11). A bounded
 * circular ring over caller-provided storage with class-aware overflow: INPUT is
 * lossy (drop oldest input, bump a sticky counter), CONTROL is lossless
 * (back-pressure). No allocation; pushing never blocks.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>

#include <string.h>

static uint16_t slot_at(const struct remappr_tx_queue *q, uint16_t logical)
{
	return (uint16_t)((q->head + logical) % q->cap);
}

void remappr_tx_queue_init(struct remappr_tx_queue *q,
			   struct remappr_tx_slot *slots, uint16_t cap)
{
	if (q == NULL) {
		return;
	}
	q->slots = slots;
	q->cap = cap;
	q->count = 0;
	q->head = 0;
	q->input_drops = 0;
}

static void store(struct remappr_tx_queue *q, uint16_t logical,
		  const uint8_t *frame, uint16_t len, enum remappr_tx_class cls)
{
	struct remappr_tx_slot *s = &q->slots[slot_at(q, logical)];

	s->cls = (uint8_t)cls;
	s->len = len;
	memcpy(s->data, frame, len);
}

/* Remove the logical entry at @p pos, shifting the tail down to keep the ring
 * contiguous. O(count) but only on the rare input-overflow path. */
static void evict(struct remappr_tx_queue *q, uint16_t pos)
{
	for (uint16_t k = pos; k + 1 < q->count; k++) {
		q->slots[slot_at(q, k)] = q->slots[slot_at(q, k + 1)];
	}
	q->count--;
}

int remappr_tx_queue_push(struct remappr_tx_queue *q, const uint8_t *frame,
			  uint16_t len, enum remappr_tx_class cls)
{
	if (q == NULL || q->slots == NULL || frame == NULL || q->cap == 0) {
		return REMAPPR_NP_EINVAL;
	}
	if (len == 0 || len > REMAPPR_TX_SLOT_SIZE) {
		return REMAPPR_NP_EINVAL;
	}

	if (q->count < q->cap) {
		store(q, q->count, frame, len, cls);
		q->count++;
		return REMAPPR_NP_OK;
	}

	/* Queue full. */
	if (cls == REMAPPR_TX_CONTROL) {
		return REMAPPR_NP_EFULL; /* never drop control — back-pressure */
	}

	/* INPUT overflow: evict the oldest queued input; if none exists (all
	 * CONTROL), drop this new input instead. Either way bump the counter. */
	q->input_drops++;
	for (uint16_t k = 0; k < q->count; k++) {
		if (q->slots[slot_at(q, k)].cls == REMAPPR_TX_INPUT) {
			evict(q, k);
			store(q, q->count, frame, len, cls);
			q->count++;
			return REMAPPR_NP_OK;
		}
	}
	return REMAPPR_NP_OK; /* dropped the new input; nothing evictable */
}

int remappr_tx_queue_pop(struct remappr_tx_queue *q, uint8_t *out,
			 uint16_t out_cap, enum remappr_tx_class *out_cls)
{
	struct remappr_tx_slot *s;

	if (q == NULL || q->slots == NULL || out == NULL) {
		return REMAPPR_NP_EINVAL;
	}
	if (q->count == 0) {
		return REMAPPR_NP_EEMPTY;
	}

	s = &q->slots[q->head];
	if (out_cap < s->len) {
		return REMAPPR_NP_ENOSPC;
	}

	memcpy(out, s->data, s->len);
	if (out_cls != NULL) {
		*out_cls = (enum remappr_tx_class)s->cls;
	}

	q->head = (uint16_t)((q->head + 1) % q->cap);
	q->count--;

	return (int)s->len;
}

uint16_t remappr_tx_queue_count(const struct remappr_tx_queue *q)
{
	return (q != NULL) ? q->count : 0;
}

uint32_t remappr_tx_queue_input_drops(const struct remappr_tx_queue *q)
{
	return (q != NULL) ? q->input_drops : 0;
}
