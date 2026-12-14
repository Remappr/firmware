/*
 * Remappr control transport — shared inbound request queue.
 *
 * Every host control transport (USB vendor-HID, BLE GATT) receives request
 * frames in an interrupt/RX-thread callback and hands them to the application
 * main loop through a small Zephyr message queue. The queue mechanics are
 * identical across transports — a fixed-slot ring, non-blocking enqueue that
 * drops the oldest frame on overflow (the host serialises on responses, so this
 * is a safety net, not a hot path), and a non-blocking poll into a caller
 * buffer. Only the wire-out side (HID report vs GATT notify) and the connection
 * ownership differ, and those stay in each transport.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONTROL_INQ_H_
#define REMAPPR_CONTROL_INQ_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <remappr/app_loop.h>
#include <remappr/control.h> /* REMAPPR_CONTROL_MAX_OUTSTANDING (queue depth) */

/* Largest inbound control frame: a USB vendor-HID report and a BLE control
 * write are both 64 bytes. Transports BUILD_ASSERT their own cap fits this. */
#define REMAPPR_CTRL_INQ_MSG_MAX 64

struct remappr_ctrl_inq_msg {
	uint8_t len;
	uint8_t data[REMAPPR_CTRL_INQ_MSG_MAX];
};

/* Define a transport's inbound queue. Its depth IS the pipelining limit the
 * control core advertises in GET_LIMITS (max_outstanding), so a host that stays
 * within the advertised limit never has a request dropped here. */
#define REMAPPR_CTRL_INQ_DEFINE(name)                                          \
	K_MSGQ_DEFINE(name, sizeof(struct remappr_ctrl_inq_msg),               \
		      REMAPPR_CONTROL_MAX_OUTSTANDING, 4)

/* Enqueue @p len bytes of @p buf without blocking (safe from ISR / BT RX
 * thread). On overflow the oldest frame is dropped to make room. Returns true
 * iff a frame was dropped, so the caller can log a transport-specific warning. */
static inline bool remappr_ctrl_inq_put(struct k_msgq *q, const void *buf,
					uint16_t len)
{
	struct remappr_ctrl_inq_msg msg;
	uint16_t n = len < REMAPPR_CTRL_INQ_MSG_MAX ? len : REMAPPR_CTRL_INQ_MSG_MAX;
	bool dropped = false;

	msg.len = (uint8_t)n;
	memcpy(msg.data, buf, n);

	if (k_msgq_put(q, &msg, K_NO_WAIT) != 0) {
		struct remappr_ctrl_inq_msg discard;

		(void)k_msgq_get(q, &discard, K_NO_WAIT);
		(void)k_msgq_put(q, &msg, K_NO_WAIT);
		dropped = true;
	}
	remappr_app_loop_wake(); /* the run loop serves control between events */
	return dropped;
}

/* Dequeue one frame into @p out (truncated to @p cap) without blocking.
 * Returns the byte count, or 0 if the queue is empty. */
static inline int remappr_ctrl_inq_poll(struct k_msgq *q, uint8_t *out,
					size_t cap)
{
	struct remappr_ctrl_inq_msg msg;

	if (k_msgq_get(q, &msg, K_NO_WAIT) != 0) {
		return 0;
	}

	size_t n = msg.len < cap ? msg.len : cap;

	memcpy(out, msg.data, n);
	return (int)n;
}

#endif /* REMAPPR_CONTROL_INQ_H_ */
