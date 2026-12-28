/*
 * Remappr node-bus — function reports (docs/plans/universal-device-model.md §9.2):
 * the whole state of a member's gamepad, on its way to the coordinator.
 *
 * A report never enters a port's TX queue. The newest state of each source waits
 * in a slot beside it, and nb_kick_tx() takes one only when the queue is empty, so
 * a key waits for one report already on the wire at most and nothing starves.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/function.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* Changes of axes alone are this far apart; buttons and the hat do not wait. */
#define FNR_AXES_US   2000U
/* A state that is not at rest is sent again this often, so a lost report heals. */
#define FNR_REPEAT_US 250000U
/* HELLOs that repeat the parent's answer to a child are this far apart. */
#define FNR_HELLO_MS  100U

/* Members a relay holds a report for at one moment (a coordinator takes four). */
#define FNR_RELAYED 4

/* The parent's answer a relay repeats, or the main's own (fnr_answer()). */
#define FNR_TAKES   BIT(0) /* function reports reach a coordinator that takes them */
#define FNR_GAMEPAD BIT(1) /* and it has a gamepad (HELLO function bits) */

/* This node's own state. Submitted by any thread, sent by the node_bus thread. */
static struct k_spinlock fnr_lock;
static struct {
	uint8_t  want[REMAPPR_FN_REPORT_GAMEPAD_LEN];
	uint8_t  sent[REMAPPR_FN_REPORT_GAMEPAD_LEN];
	uint32_t sent_us;
	uint8_t  seq;
	bool     have;  /* want was submitted since the parent last took reports */
	bool     fresh; /* the parent has not been told yet: send whatever it says */
} fnr_own;

/* Reports on their way up from below, node_bus thread only. */
static struct {
	uint8_t src; /* 0 = free */
	uint8_t port;
	uint8_t payload[REMAPPR_FN_REPORT_WIRE_MAX];
} fnr_relayed[FNR_RELAYED];
static uint8_t fnr_next; /* whose turn it is: 0 = our own, then fnr_relayed[] */

static remappr_node_bus_fn_report_cb fnr_sink;

void remappr_node_bus_set_fn_report_sink(remappr_node_bus_fn_report_cb cb)
{
	fnr_sink = cb;
	k_sem_give(&nb_wake); /* the children hear of it (nb_fnr_service) */
}

/* A parent that takes reports, and we have an id from it. */
static bool fnr_open(const struct nb_port *up)
{
	return !nb_role_is_main() && up->child >= NB_CHILD_ASSIGNED &&
	       (up->peer_caps & REMAPPR_NODE_CAP_FN_REPORT) != 0U;
}

int remappr_node_bus_fn_report(uint8_t fn, const uint8_t *data, uint8_t len)
{
	if (fn != REMAPPR_FN_REPORT_GAMEPAD || data == NULL ||
	    len != REMAPPR_FN_REPORT_GAMEPAD_LEN) {
		return -EINVAL;
	}
	if (nb_role_is_main() || nb_upstream < 0) {
		return -ENODEV;
	}
	/* Racy reads of what the node_bus thread writes, as in
	 * remappr_node_bus_submit_input(): it looks again before it sends. */
	const struct nb_port *up = &nb_ports[nb_upstream];

	if (up->child != NB_CHILD_READY) {
		return -EAGAIN;
	}
	if ((up->peer_caps & REMAPPR_NODE_CAP_FN_REPORT) == 0U) {
		return -ENOTSUP;
	}
	K_SPINLOCK(&fnr_lock) {
		memcpy(fnr_own.want, data, sizeof(fnr_own.want));
		fnr_own.fresh |= !fnr_own.have;
		fnr_own.have = true;
	}
	k_sem_give(&nb_wake);
	return 0;
}

/* How long our own state still waits, in us: 0 = due, UINT32_MAX = nothing to
 * say. fnr_lock held. */
static uint32_t fnr_own_wait(uint32_t now_us)
{
	const uint32_t since = now_us - fnr_own.sent_us;
	uint32_t gap;

	if (!fnr_own.have) {
		return UINT32_MAX;
	}
	if (fnr_own.fresh ||
	    memcmp(fnr_own.want, fnr_own.sent, REMAPPR_FN_REPORT_GAMEPAD_KEYS_LEN) != 0) {
		return 0U;
	}
	if (memcmp(fnr_own.want, fnr_own.sent, sizeof(fnr_own.want)) != 0) {
		gap = FNR_AXES_US;
	} else if (!remappr_fn_report_gamepad_at_rest(fnr_own.want)) {
		gap = FNR_REPEAT_US;
	} else {
		return UINT32_MAX;
	}
	return (since >= gap) ? 0U : gap - since;
}

/* One hop: a node that does not know the type drops the frame (hop_limit 0). */
static int fnr_frame(uint16_t src, const uint8_t *payload, uint8_t *frame, size_t cap)
{
	const struct remappr_ctrl_header h = {
		.len = REMAPPR_FN_REPORT_WIRE_MAX,
		.type = REMAPPR_PKT_FN_REPORT,
		.src = src,
		.dst = REMAPPR_CTRL_BROADCAST,
		.timestamp = k_uptime_get_32() * 1000U,
	};

	return remappr_ctrl_frame(&h, payload, frame, cap);
}

static int fnr_take_own(const struct nb_port *p, uint8_t *frame, size_t cap)
{
	uint8_t payload[REMAPPR_FN_REPORT_WIRE_MAX] = {REMAPPR_FN_REPORT_GAMEPAD};
	const uint32_t now_us = nb_ts_now();
	bool due = false;

	K_SPINLOCK(&fnr_lock) {
		due = fnr_own_wait(now_us) == 0U;
		if (due) {
			payload[2] = fnr_own.seq++;
			memcpy(&payload[REMAPPR_FN_REPORT_HDR_LEN], fnr_own.want,
			       sizeof(fnr_own.want));
			memcpy(fnr_own.sent, fnr_own.want, sizeof(fnr_own.sent));
			fnr_own.sent_us = now_us;
			fnr_own.fresh = false;
		}
	}
	return due ? fnr_frame(p->my_short_id, payload, frame, cap) : 0;
}

int nb_fnr_take(const struct nb_port *p, uint8_t *frame, size_t cap)
{
	if (p->dir != NB_UPSTREAM || p->child != NB_CHILD_READY || !fnr_open(p)) {
		return 0;
	}
	/* In turn, so a member at full rate does not hold up another's. */
	for (uint8_t i = 0; i <= FNR_RELAYED; i++) {
		const uint8_t at = (uint8_t)((fnr_next + i) % (FNR_RELAYED + 1));
		int n = 0;

		if (at == 0U) {
			n = fnr_take_own(p, frame, cap);
		} else if (fnr_relayed[at - 1U].src != 0U) {
			n = fnr_frame(fnr_relayed[at - 1U].src, fnr_relayed[at - 1U].payload,
				      frame, cap);
			fnr_relayed[at - 1U].src = 0U;
		}
		if (n > 0) {
			fnr_next = (uint8_t)((at + 1U) % (FNR_RELAYED + 1));
			return n;
		}
	}
	return 0;
}

k_timeout_t nb_fnr_timeout(k_timeout_t tick)
{
	uint32_t wait = UINT32_MAX;

	K_SPINLOCK(&fnr_lock) {
		wait = fnr_own_wait(nb_ts_now());
	}
	/* Due but not sent: the wire is busy, and its end wakes the thread. Only an
	 * axis change waits for less than a tick. */
	return (wait == 0U || wait > FNR_AXES_US) ? tick : K_USEC(wait);
}

/* Whether another port's direct child holds @p src. Deeper ids are not known
 * here; the main checks every id against the port it came through. */
static bool fnr_other_ports_id(const struct nb_port *p, uint16_t src)
{
	for (int i = 0; i < NB_PORT_COUNT; i++) {
		const struct nb_port *q = &nb_ports[i];

		if (q != p && q->dir == NB_DOWNSTREAM && q->join.state >= REMAPPR_JOIN_TIME_SYNC &&
		    q->join.state <= REMAPPR_JOIN_READY && q->join.short_id == src) {
			return true;
		}
	}
	return false;
}

static void fnr_relay(const struct nb_port *p, uint16_t src, const uint8_t *payload)
{
	int slot = -1;

	if (nb_upstream < 0 || !fnr_open(&nb_ports[nb_upstream]) ||
	    src == nb_ports[nb_upstream].my_short_id || fnr_other_ports_id(p, src)) {
		return;
	}
	for (int i = 0; i < FNR_RELAYED; i++) {
		if (fnr_relayed[i].src == src) {
			slot = i; /* the latest wins */
			break;
		}
		if (slot < 0 && fnr_relayed[i].src == 0U) {
			slot = i;
		}
	}
	if (slot < 0) {
		LOG_DBG("%s: function report of %u dropped, no slot", p->name, src);
		return; /* its repeat heals it */
	}
	fnr_relayed[slot].src = (uint8_t)src;
	fnr_relayed[slot].port = (uint8_t)(p - nb_ports);
	memcpy(fnr_relayed[slot].payload, payload, REMAPPR_FN_REPORT_WIRE_MAX);
	k_sem_give(&nb_wake); /* the port up may have had its turn in this pass */
}

void nb_fnr_on_report(struct nb_port *p, const struct remappr_ctrl_header *h,
		      const uint8_t *payload)
{
	struct remappr_fn_report r;

	/* Only from a joined child that says it sends them, under a real id. */
	if (p->dir != NB_DOWNSTREAM || p->join.state < REMAPPR_JOIN_TIME_SYNC ||
	    p->join.state > REMAPPR_JOIN_READY ||
	    (p->peer_caps & REMAPPR_NODE_CAP_FN_REPORT) == 0U ||
	    h->src == 0U || h->src > NB_SID_MAX ||
	    remappr_fn_report_decode(payload, h->len, &r) != REMAPPR_NP_OK) {
		LOG_DBG("%s: function report of %u refused", p->name, h->src);
		return;
	}
	if (!nb_role_is_main()) {
		fnr_relay(p, h->src, payload);
	} else if (fnr_sink != NULL && nb_fnr_owns(p, h->src)) {
		fnr_sink((uint8_t)h->src, &r);
	} else {
		return;
	}
	nb_power_input(); /* §5.8: a member's input is cluster activity */
}

void nb_fnr_departed(const struct nb_port *p)
{
	for (int i = 0; i < FNR_RELAYED; i++) {
		if (fnr_relayed[i].port == (uint8_t)(p - nb_ports)) {
			fnr_relayed[i].src = 0U;
		}
	}
}

void nb_fnr_rejoined(void)
{
	K_SPINLOCK(&fnr_lock) {
		fnr_own.fresh = true;
	}
}

static uint8_t fnr_answer(void)
{
	if (nb_role_is_main()) {
		return (fnr_sink != NULL) ? FNR_TAKES : 0U;
	}
	if (nb_upstream < 0 ||
	    (nb_ports[nb_upstream].peer_caps & REMAPPR_NODE_CAP_FN_REPORT) == 0U) {
		return 0U;
	}
	return FNR_TAKES | ((nb_ports[nb_upstream].fnr_peer_functions & REMAPPR_FN_GAMEPAD)
				    ? FNR_GAMEPAD : 0U);
}

void nb_fnr_hello_fill(struct nb_port *p, struct remappr_hello *hello)
{
	if (p->dir == NB_UPSTREAM) {
		hello->caps |= REMAPPR_NODE_CAP_FN_REPORT; /* we may send them */
		return;
	}
	p->fnr_said = fnr_answer();
	p->fnr_said_ms = k_uptime_get_32();
	p->fnr_heard = false;
	if (p->fnr_said & FNR_TAKES) {
		hello->caps |= REMAPPR_NODE_CAP_FN_REPORT;
	}
	/* A child sees only us, so what the coordinator has is ours to repeat. */
	if (!nb_role_is_main()) {
		hello->function_bits &= ~REMAPPR_FN_GAMEPAD;
		hello->function_bits |= (p->fnr_said & FNR_GAMEPAD) ? REMAPPR_FN_GAMEPAD : 0U;
	}
}

void nb_fnr_service(struct nb_port *p, uint32_t now)
{
	if (p->dir == NB_UPSTREAM) {
		if (!fnr_open(p)) {
			/* Whoever takes our state next starts from a new submit. */
			K_SPINLOCK(&fnr_lock) {
				fnr_own.have = false;
			}
			for (int i = 0; i < FNR_RELAYED; i++) {
				fnr_relayed[i].src = 0U;
			}
		}
		return;
	}
	/* A joined child answers each of our HELLOs with one of its own, which tells
	 * us it has heard. So one HELLO per change, and again if it got lost. */
	if (p->join.state >= REMAPPR_JOIN_TIME_SYNC && p->join.state <= REMAPPR_JOIN_READY &&
	    (p->fnr_said != fnr_answer() || !p->fnr_heard) &&
	    (now - p->fnr_said_ms) >= FNR_HELLO_MS) {
		nb_send_hello(p);
	}
}
