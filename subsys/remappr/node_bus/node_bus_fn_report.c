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

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/byte_order.h>
#include <remappr/function.h>

#include "node_bus_internal.h"

LOG_MODULE_DECLARE(remappr_node_bus, CONFIG_REMAPPR_NODE_BUS_LOG_LEVEL);

/* Changes of axes alone are this far apart; buttons and the hat do not wait. */
#define FNR_AXES_US   2000U
/* A state that is not at rest is sent again this often, so a lost report heals. */
#define FNR_REPEAT_US 250000U
/* A child hears of a changed answer at most this often... */
#define FNR_HELLO_MS  100U
/* ...and again when its heartbeat still names another one after two of them. */
#define FNR_HEARD_MS  (2U * (uint32_t)CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_MS)
/* How far an axis moves before it counts as input: 1/32 of its half travel. */
#define FNR_MOVED     1024

/* Members whose reports a node keeps apart (a coordinator takes four). */
#define FNR_SOURCES 4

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

/* The members below that send reports, node_bus thread only. */
struct fnr_source {
	uint8_t src; /* 0 = free */
	uint8_t port;
	bool    waiting; /* relay: payload is on its way up */
	uint8_t payload[REMAPPR_FN_REPORT_WIRE_MAX];
	/* The state that last counted as input (§5.8, fnr_is_input()). */
	uint8_t counted[REMAPPR_FN_REPORT_GAMEPAD_LEN];
};
static struct fnr_source fnr_sources[FNR_SOURCES];
static uint8_t fnr_next; /* whose turn it is: 0 = our own, then fnr_sources[] */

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
	bool news = false;

	K_SPINLOCK(&fnr_lock) {
		news = !fnr_own.have || memcmp(fnr_own.want, data, sizeof(fnr_own.want)) != 0;
		memcpy(fnr_own.want, data, sizeof(fnr_own.want));
		fnr_own.fresh |= !fnr_own.have;
		fnr_own.have = true;
	}
	if (news) {
		k_sem_give(&nb_wake);
	}
	return 0;
}

bool remappr_node_bus_fn_report_taken(uint8_t fn)
{
	/* Racy reads of aligned scalars, like remappr_node_bus_upstream_caps(). */
	return (remappr_node_bus_upstream_caps() & REMAPPR_NODE_CAP_FN_REPORT) != 0U &&
	       (nb_ports[nb_upstream].fnr_peer_functions & BIT(fn)) != 0U;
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
	for (uint8_t i = 0; i <= FNR_SOURCES; i++) {
		const uint8_t at = (uint8_t)((fnr_next + i) % (FNR_SOURCES + 1));
		int n = 0;

		if (at == 0U) {
			n = fnr_take_own(p, frame, cap);
		} else if (fnr_sources[at - 1U].waiting) {
			n = fnr_frame(fnr_sources[at - 1U].src, fnr_sources[at - 1U].payload,
				      frame, cap);
			fnr_sources[at - 1U].waiting = false;
		}
		if (n > 0) {
			fnr_next = (uint8_t)((at + 1U) % (FNR_SOURCES + 1));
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

/* The entry of member @p src behind @p p, a new one if need be. NULL when every
 * entry has a report waiting. A fifth member takes over an entry, so of more than
 * four at once some repeats count as input again. */
static struct fnr_source *fnr_source_of(const struct nb_port *p, uint16_t src)
{
	const uint8_t port = (uint8_t)(p - nb_ports);
	struct fnr_source *s = NULL;

	for (int i = 0; i < FNR_SOURCES; i++) {
		struct fnr_source *e = &fnr_sources[i];

		if (e->src == src && e->port == port) {
			return e;
		}
		if (!e->waiting && (s == NULL || (s->src != 0U && e->src == 0U))) {
			s = e;
		}
	}
	if (s != NULL) {
		*s = (struct fnr_source){.src = (uint8_t)src, .port = port,
					 .counted = {[4] = 8U}}; /* at rest */
	}
	return s;
}

/* Whether @p now is something the user did since @p counted: a button, the hat, or
 * an axis that moved. A repeat is not, nor the jitter of an axis left somewhere:
 * both go on for as long as a throttle is not at 0, and would keep the whole
 * cluster awake. */
static bool fnr_is_input(const uint8_t *counted, const uint8_t *now)
{
	if (memcmp(counted, now, REMAPPR_FN_REPORT_GAMEPAD_KEYS_LEN) != 0) {
		return true;
	}
	for (size_t i = REMAPPR_FN_REPORT_GAMEPAD_KEYS_LEN; i < REMAPPR_FN_REPORT_GAMEPAD_LEN;
	     i += 2U) {
		if (abs((int16_t)rd_u16(&now[i]) - (int16_t)rd_u16(&counted[i])) > FNR_MOVED) {
			return true;
		}
	}
	return false;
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
	const bool is_main = nb_role_is_main();

	if (is_main ? (fnr_sink == NULL || !nb_fnr_owns(p, h->src))
		 : (nb_upstream < 0 || !fnr_open(&nb_ports[nb_upstream]) ||
		    h->src == nb_ports[nb_upstream].my_short_id ||
		    fnr_other_ports_id(p, h->src))) {
		return;
	}

	struct fnr_source *s = fnr_source_of(p, h->src);

	if (s == NULL) {
		LOG_DBG("%s: function report of %u dropped, no room", p->name, h->src);
		return; /* its repeat heals it */
	}
	if (fnr_is_input(s->counted, r.data)) {
		memcpy(s->counted, r.data, sizeof(s->counted));
		nb_power_input(); /* §5.8: a member's input is cluster activity */
	}
	if (is_main) {
		fnr_sink((uint8_t)h->src, &r);
		return;
	}
	memcpy(s->payload, payload, sizeof(s->payload)); /* the latest wins */
	s->waiting = true;
	k_sem_give(&nb_wake); /* the port up may have had its turn in this pass */
}

void nb_fnr_departed(const struct nb_port *p)
{
	for (int i = 0; i < FNR_SOURCES; i++) {
		if (p->dir == NB_UPSTREAM) {
			fnr_sources[i].waiting = false; /* nobody to pass it to */
		} else if (fnr_sources[i].port == (uint8_t)(p - nb_ports)) {
			fnr_sources[i] = (struct fnr_source){0};
		}
	}
}

void nb_fnr_rejoined(void)
{
	K_SPINLOCK(&fnr_lock) {
		fnr_own.fresh = true;
	}
}

/* What a child is to know now. The main's own functions are in its HELLO anyway. */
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
	const uint8_t answer = fnr_answer();

	/* A child sees only us, so what the coordinator has is ours to repeat. */
	if (!nb_role_is_main()) {
		hello->function_bits &= ~REMAPPR_FN_GAMEPAD;
		hello->function_bits |= (answer & FNR_GAMEPAD) ? REMAPPR_FN_GAMEPAD : 0U;
	}
	p->fnr_said = 0U;
	p->fnr_said_ms = k_uptime_get_32();
	if (answer & FNR_TAKES) {
		hello->caps |= REMAPPR_NODE_CAP_FN_REPORT;
		p->fnr_said = FNR_TAKES |
			      ((hello->function_bits & REMAPPR_FN_GAMEPAD) ? FNR_GAMEPAD : 0U);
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
			for (int i = 0; i < FNR_SOURCES; i++) {
				fnr_sources[i].waiting = false;
			}
		}
		return;
	}
	/* Only a joined child that sends reports has a use for the answer. Its HELLO
	 * is no proof that it got ours, the two may have crossed: its heartbeat names
	 * the answer it holds. */
	if (p->join.state < REMAPPR_JOIN_TIME_SYNC || p->join.state > REMAPPR_JOIN_READY ||
	    (p->peer_caps & REMAPPR_NODE_CAP_FN_REPORT) == 0U) {
		return;
	}
	const uint32_t since = now - p->fnr_said_ms;
	/* The main's functions are fixed, only whether it takes reports changes. */
	const uint8_t may_change = nb_role_is_main() ? FNR_TAKES : (FNR_TAKES | FNR_GAMEPAD);

	if ((((p->fnr_said ^ fnr_answer()) & may_change) != 0U) ? since >= FNR_HELLO_MS
					  : (p->fnr_known != p->fnr_said && since >= FNR_HEARD_MS)) {
		nb_send_hello(p);
	}
}

/* The answer rides the heartbeat's flags one bit up, beside BUSY. */
BUILD_ASSERT(REMAPPR_NODE_HB_FLAG_FN_REPORT == FNR_TAKES << 1 &&
	     REMAPPR_NODE_HB_FLAG_FN_GAMEPAD == FNR_GAMEPAD << 1);

uint8_t nb_fnr_heartbeat_flags(const struct nb_port *p)
{
	return (p->dir == NB_UPSTREAM && !nb_role_is_main()) ? (uint8_t)(fnr_answer() << 1) : 0U;
}

void nb_fnr_on_heartbeat(struct nb_port *p, uint8_t flags)
{
	p->fnr_known = (flags >> 1) & (FNR_TAKES | FNR_GAMEPAD);
}
