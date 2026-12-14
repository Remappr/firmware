// Pattern check: no GoF pattern (-) — rejected — a fixed ring of waiting reports with one merge callback is a plain bounded queue
/*
 * Report queue for a USB HID IN interface whose submit must never block its
 * caller: the mouse and gamepad interfaces (subsys/remappr/hid).
 *
 * usbd_hid submits zero-copy, so a report in flight owns its buffer until the
 * host reads it. One report is in flight at a time; up to a few wait behind
 * it, and the newest of those takes later reports into itself while the
 * interface's merge rule allows (mouse motion adds up, a gamepad report takes
 * the newer axes). When the host reads the report in flight, the IN-complete
 * callback sends the oldest waiting one. A submit that finds every slot taken,
 * or a report in flight the host has left unread too long, gets -EAGAIN.
 *
 * Plain state behind a spinlock: the caller does the USB submit, so the queue
 * runs on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_REPORT_QUEUE_H_
#define REMAPPR_HID_REPORT_QUEUE_H_

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/spinlock.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Fold @p next into the waiting report @p into; false leaves both alone and
 *  @p next waits as a report of its own. */
typedef bool (*remappr_hid_rq_merge_fn)(uint8_t *into, const uint8_t *next);

struct remappr_hid_rq {
	struct k_spinlock lock;
	uint8_t *tx;   /* the report in flight: the interface's UDC buffer */
	uint8_t *wait; /* depth reports of len bytes, the oldest at head   */
	remappr_hid_rq_merge_fn merge;
	uint16_t len;
	uint8_t depth;
	uint8_t head;
	uint8_t count;
	bool busy;       /* tx is in flight */
	int64_t sent_ms; /* when it went    */
};

/** A queue of @p depth waiting reports of @p len bytes, sent from @p tx. */
#define REMAPPR_HID_RQ_DEFINE(name, tx_buf, report_len, queue_depth, merge_fn)  \
	static uint8_t name##_wait[(queue_depth) * (report_len)];               \
	static struct remappr_hid_rq name = {                                   \
		.tx = (tx_buf),                                                 \
		.wait = name##_wait,                                            \
		.merge = (merge_fn),                                            \
		.len = (report_len),                                            \
		.depth = (queue_depth),                                         \
	}

/** remappr_hid_rq_offer(): the report is in tx now; submit it. */
#define REMAPPR_HID_RQ_SEND 1

static inline uint8_t *remappr_hid_rq_slot(struct remappr_hid_rq *q, uint8_t i)
{
	return &q->wait[(size_t)((q->head + i) % q->depth) * q->len];
}

/* Behind the report in flight: into the newest waiting one, else a free slot. */
static inline int remappr_hid_rq_queue(struct remappr_hid_rq *q, const uint8_t *report)
{
	if (q->count > 0U && q->merge != NULL &&
	    q->merge(remappr_hid_rq_slot(q, q->count - 1U), report)) {
		return 0;
	}
	if (q->count == q->depth) {
		return -EAGAIN;
	}
	memcpy(remappr_hid_rq_slot(q, q->count), report, q->len);
	q->count++;
	return 0;
}

static inline int remappr_hid_rq_offer_locked(struct remappr_hid_rq *q,
					      const uint8_t *report, int64_t now_ms,
					      uint32_t stall_ms)
{
	if (!q->busy) {
		memcpy(q->tx, report, q->len);
		q->busy = true;
		q->sent_ms = now_ms;
		return REMAPPR_HID_RQ_SEND;
	}
	if (now_ms - q->sent_ms > (int64_t)stall_ms) {
		return -EAGAIN; /* the host stopped reading this interface */
	}
	return remappr_hid_rq_queue(q, report);
}

/** Offer a report: REMAPPR_HID_RQ_SEND when nothing is in flight (it is in tx:
 *  submit it), 0 when it waits (or went into the newest waiting report),
 *  -EAGAIN when every slot is taken or the report in flight has gone unread
 *  for more than @p stall_ms. */
static inline int remappr_hid_rq_offer(struct remappr_hid_rq *q, const uint8_t *report,
				       int64_t now_ms, uint32_t stall_ms)
{
	k_spinlock_key_t key = k_spin_lock(&q->lock);
	int ret = remappr_hid_rq_offer_locked(q, report, now_ms, stall_ms);

	k_spin_unlock(&q->lock, key);
	return ret;
}

static inline bool remappr_hid_rq_done_locked(struct remappr_hid_rq *q, int64_t now_ms)
{
	if (!q->busy || q->count == 0U) {
		q->busy = false;
		return false;
	}
	memcpy(q->tx, remappr_hid_rq_slot(q, 0U), q->len);
	q->head = (uint8_t)((q->head + 1U) % q->depth);
	q->count--;
	q->sent_ms = now_ms;
	return true;
}

/** The host read the report in flight: true when the oldest waiting one is in
 *  tx now (submit it), false when none waits. */
static inline bool remappr_hid_rq_done(struct remappr_hid_rq *q, int64_t now_ms)
{
	k_spinlock_key_t key = k_spin_lock(&q->lock);
	bool next = remappr_hid_rq_done_locked(q, now_ms);

	k_spin_unlock(&q->lock, key);
	return next;
}

/** Nothing in flight and nothing waiting: tx could not be submitted, or the
 *  interface came or went (its transfers went with the configuration). */
static inline void remappr_hid_rq_reset(struct remappr_hid_rq *q)
{
	k_spinlock_key_t key = k_spin_lock(&q->lock);

	q->busy = false;
	q->head = 0U;
	q->count = 0U;
	k_spin_unlock(&q->lock, key);
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_REPORT_QUEUE_H_ */
