/*
 * One gamepad for the host out of several: this node's own and its members'
 * (docs/plans/universal-device-model.md §9.2).
 *
 * Buttons and hat directions are held by whoever holds them. An axis has one owner at
 * a time, the gamepad that moved it last, and follows it exactly. Letting go of a stick
 * is not moving it.
 *
 * Threads:
 *   node-bus thread: stores a member's newest report in members[], under `lock`, and
 *                    wakes the run loop when it changed. Drops the ones that left.
 *   run loop:        everything else. It copies members[] under `lock`, then merges and
 *                    sends without it, so a report that arrives meanwhile is seen by
 *                    the next pass.
 *
 * What counts as the user's activity (§5.8) is the node bus's to say, not this file's:
 * it sees every repeat.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>

#include <remappr/app_loop.h>
#include <remappr/byte_order.h>
#include <remappr/cluster_coord.h>
#include <remappr/host_link.h>
#include <remappr/joystick.h>
#include <remappr/node_bus.h>

#include "cluster_gamepad.h"

LOG_MODULE_DECLARE(remappr_cluster, LOG_LEVEL_INF);

#define MEMBERS 4
#define SOURCES (1 + MEMBERS) /* this node's own first */

/* How far an axis moves before that counts as a move: 1/32 of its half travel, more than
 * the jitter of an uncalibrated stick. */
#define MOVED 1024
/* An owner keeps its axis until it has been still for this long, so two sticks moved
 * at once do not take it from each other, and one swept through its centre does not
 * lose it there. */
#define STILL_MS 250U

/* A stick that is let go springs through its centre and swings out on the other side, by
 * 5 to 20 % of its half travel. Within a quarter of it a value there may be that swing. */
#define SWING 8192

/* While something is held, look at least this often: for silence and a host that
 * changed. */
#define LOOK_MS 250U
/* A member repeats a held state every 250 ms. Without that for this long, it lost it (its
 * last report never arrived, or it restarted). 1.5 s by default, 3 s with the BUSY grace:
 *
 * - The bus's own departure time (1 s, or 2.5 s for a member that says it is BUSY). A
 *   member that writes a config to its flash is silent for that long at most, or its port
 *   departs, and its keys stay down until then: so does its gamepad.
 * - 500 ms on top: a repeat may just have been due when the silence began (250 ms), and
 *   it leaves only once the TX queue is empty. While configs are pulled without a pause
 *   that is 8 ms late at 1 Mbaud and 83 ms at a tenth of it (tests/fn_report). */
#if defined(CONFIG_REMAPPR_NODE_BUS_FAILOVER)
#define SILENT_MS (CONFIG_REMAPPR_NODE_BUS_BUSY_TIMEOUT_MS + 2U * LOOK_MS)
#else
#define SILENT_MS (CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 2U * LOOK_MS)
#endif

#define RETRY_MIN_MS 10U
#define RETRY_MAX_MS 1000U

BUILD_ASSERT(REMAPPR_JOY_REPORT_LEN == REMAPPR_FN_REPORT_GAMEPAD_LEN);

static const uint8_t at_rest[REMAPPR_JOY_REPORT_LEN] = {[4] = REMAPPR_JOY_HAT_CENTRED};

/* ---- the members: node-bus thread and run loop, under `lock` ---------------- */

struct member {
	uint8_t src; /* short-id, 0 = free */
	uint8_t report[REMAPPR_JOY_REPORT_LEN];
	uint32_t heard_ms;
};
static struct k_spinlock lock;
static struct member members[MEMBERS];
static bool crowded; /* one found no room, and was told so; none has left since */

static void on_report(uint8_t src, const struct remappr_fn_report *r)
{
	bool changed = false;
	bool no_room = false;

	K_SPINLOCK(&lock) {
		struct member *m = NULL;

		for (int i = 0; i < MEMBERS; i++) {
			if (members[i].src == src) {
				m = &members[i];
				break;
			}
			if (m == NULL && members[i].src == 0U) {
				m = &members[i];
			}
		}
		if (m == NULL) {
			no_room = !crowded;
			crowded = true;
			K_SPINLOCK_BREAK;
		}
		changed = m->src != src || memcmp(m->report, r->data, sizeof(m->report)) != 0;
		m->src = src;
		memcpy(m->report, r->data, sizeof(m->report));
		m->heard_ms = k_uptime_get_32();
	}
	if (no_room) {
		LOG_WRN("gamepad: node %u ignored, %u members have one already", src, MEMBERS);
	}
	if (changed) {
		remappr_app_loop_wake();
	}
}

void remappr_coord_gamepad_left(uint16_t short_id)
{
	bool left = false;

	K_SPINLOCK(&lock) {
		for (int i = 0; i < MEMBERS; i++) {
			if (short_id != 0U && members[i].src == short_id) {
				members[i].src = 0U;
				crowded = false;
				left = true;
			}
		}
	}
	if (left) {
		remappr_app_loop_wake();
	}
}

void remappr_coord_gamepad_role(void)
{
	K_SPINLOCK(&lock) {
		memset(members, 0, sizeof(members));
		crowded = false;
	}
	remappr_app_loop_wake();
}

void remappr_coord_gamepad_start(void)
{
	remappr_node_bus_set_fn_report_sink(on_report);
}

/* ---- merging: run loop only from here on ------------------------------------ */

#define NOBODY 0xFFU

static uint8_t own[REMAPPR_JOY_REPORT_LEN] = {[4] = REMAPPR_JOY_HAT_CENTRED};
static uint8_t merged[REMAPPR_JOY_REPORT_LEN] = {[4] = REMAPPR_JOY_HAT_CENTRED};

static struct {
	uint8_t owner; /* source, or NOBODY */
	uint32_t moved_ms;
	uint8_t homing; /* sources on their way back to the centre, one bit each */
	uint32_t homing_ms[SOURCES];
	int16_t mark[SOURCES]; /* where each source last counted as moved */
} axes[REMAPPR_GAMEPAD_AXES] = {[0 ... REMAPPR_GAMEPAD_AXES - 1] = {.owner = NOBODY}};

static uint8_t seen[MEMBERS]; /* whose marks and axes those of a member's place are */
static uint32_t last_ms;      /* the last pass */
static uint32_t next_ms;      /* when the next one is due, if `timed` */
static bool timed;

static void due_in(uint32_t now, uint32_t ms)
{
	if (!timed || (int32_t)(now + ms - next_ms) < 0) {
		next_ms = now + ms;
		timed = true;
	}
}

static int distance(int16_t a, int16_t b)
{
	return abs((int)a - (int)b);
}

static bool is_homing(int a, uint8_t s)
{
	return (axes[a].homing & BIT(s)) != 0U;
}

static void set_homing(int a, uint8_t s, bool on, uint32_t now)
{
	WRITE_BIT(axes[a].homing, s, on);
	axes[a].homing_ms[s] = now;
}

/* Whether source @p s, away from its mark on axis @p a, moved it, the owner being
 * @p still. A stick that springs home did not, swing included: it would take the axis
 * from one that is held. One that is still off centre after a while did: a throttle
 * pulled back, a stick moved gently to the other side. */
static bool is_a_move(int a, uint8_t s, int16_t v, bool still, uint32_t now)
{
	const int mark = axes[a].mark[s];
	/* It went through the centre, where the mark is now. */
	const bool through = is_homing(a, s) && mark == 0;
	const bool swing = abs((int)v) <= SWING;
	const bool back = (through && swing) ||
			  (abs((int)v) < abs(mark) && ((mark > 0) == (v > 0) || swing));

	if (!still) {
		axes[a].mark[s] = v; /* too late: this move is spent */
		set_homing(a, s, back, now);
		return false;
	}
	if (!back) {
		return true;
	}
	if (!is_homing(a, s)) {
		set_homing(a, s, true, now);
	}

	const uint32_t since = now - axes[a].homing_ms[s];

	if (since < STILL_MS) {
		due_in(now, STILL_MS - since);
	} else if (v != 0) {
		return true;
	}
	if (v == 0) {
		axes[a].mark[s] = 0; /* let go */
	}
	return false;
}

static void give(int a, uint8_t to, const int16_t *v, uint32_t moved_ms)
{
	axes[a].owner = to;
	axes[a].moved_ms = moved_ms;
	memcpy(axes[a].mark, v, sizeof(axes[a].mark)); /* the next to move starts from here */
}

/* The source furthest off centre, further than @p than, or NOBODY. */
static uint8_t furthest(const int16_t *v, int than)
{
	uint8_t best = NOBODY;

	for (uint8_t s = 0U; s < SOURCES; s++) {
		if (distance(v[s], 0) > than) {
			than = distance(v[s], 0);
			best = s;
		}
	}
	return best;
}

/* Axis @p a out of every source's @p v. */
static int16_t merge_axis(int a, const int16_t *v, uint32_t now)
{
	const uint8_t owner = axes[a].owner;
	uint8_t mover = NOBODY;
	bool still = true;
	int far = MOVED;

	if (owner != NOBODY) {
		if (distance(v[owner], axes[a].mark[owner]) > MOVED) {
			axes[a].mark[owner] = v[owner];
			axes[a].moved_ms = now;
		}
		still = now - axes[a].moved_ms >= STILL_MS;
	}
	for (uint8_t s = 0U; s < SOURCES; s++) {
		const int d = distance(v[s], axes[a].mark[s]);

		if (d <= MOVED && axes[a].mark[s] != 0) {
			WRITE_BIT(axes[a].homing, s, 0); /* it turned round */
		}
		if (s != owner && d > MOVED && is_a_move(a, s, v[s], still, now) && d > far) {
			far = d;
			mover = s;
		}
	}

	if (mover != NOBODY) {
		give(a, mover, v, now);
	} else if (owner == NOBODY) {
		const uint8_t next = furthest(v, 0);

		if (next == NOBODY) {
			return 0;
		}
		give(a, next, v, now - STILL_MS);
	} else if (v[owner] == 0) {
		/* Let go: another that is held over, not only jittering, has it. */
		const uint8_t next = furthest(v, MOVED);

		if (next != NOBODY && still) {
			give(a, next, v, now - STILL_MS);
		} else if (next != NOBODY) {
			due_in(now, axes[a].moved_ms + STILL_MS - now);
		}
	}
	return v[axes[a].owner];
}

static void merge(uint32_t now)
{
	const uint8_t *report[SOURCES] = {own};
	struct member m[MEMBERS];
	struct remappr_joy_report out = {0};
	struct remappr_joy_state hats = {0};
	/* A pass is due every LOOK_MS while anything is held. One that comes much later
	 * means that this node stood still, and heard nobody meanwhile. */
	const uint32_t gap = now - last_ms;
	const uint32_t stood = (gap > 2U * LOOK_MS) ? gap : 0U;

	last_ms = now;
	K_SPINLOCK(&lock) {
		for (int i = 0; i < MEMBERS; i++) {
			struct member *const p = &members[i];

			p->heard_ms += MIN(stood, now - p->heard_ms);
			if (p->src != 0U && now - p->heard_ms > SILENT_MS) {
				memcpy(p->report, at_rest, sizeof(p->report));
			}
		}
		memcpy(m, members, sizeof(m));
	}

	for (int i = 0; i < MEMBERS; i++) {
		report[1 + i] = (m[i].src != 0U) ? m[i].report : at_rest;
		if (memcmp(report[1 + i], at_rest, sizeof(at_rest)) != 0) {
			due_in(now, LOOK_MS);
		}
		if (m[i].src == seen[i]) {
			continue;
		}
		seen[i] = m[i].src; /* gone, or somebody else: nothing is inherited */
		for (int a = 0; a < REMAPPR_GAMEPAD_AXES; a++) {
			axes[a].mark[1 + i] = 0;
			WRITE_BIT(axes[a].homing, 1 + i, 0);
			if (axes[a].owner == 1 + i) {
				axes[a].owner = NOBODY;
			}
		}
	}

	for (int s = 0; s < SOURCES; s++) {
		out.buttons |= rd_u32(&report[s][0]);
		remappr_joy_hat_dir(&hats, report[s][4], true); /* ignores one off the scale */
	}
	out.hat = remappr_joy_hat(hats.dir_held, REMAPPR_JOY_HAT_8WAY);
	for (int a = 0; a < REMAPPR_GAMEPAD_AXES; a++) {
		int16_t v[SOURCES];

		for (int s = 0; s < SOURCES; s++) {
			v[s] = (int16_t)rd_u16(&report[s][5 + 2 * a]);
		}
		out.axis[a] = merge_axis(a, v, now);
	}
	remappr_joy_report_encode(&out, merged);
}

/* ---- the host ---------------------------------------------------------------- */

static struct {
	const struct remappr_hid_sink *link; /* the active one, and the best of our own: */
	uint8_t own_class;                   /* a host that comes or goes changes one */
	bool known;                          /* that host has `shown` */
	bool owed; /* a host was left with something held, and may still have it so */
	uint8_t shown[REMAPPR_JOY_REPORT_LEN];
	uint8_t tried[REMAPPR_JOY_REPORT_LEN];
	uint32_t backoff_ms; /* 0 = the last try went through */
	uint32_t tried_ms;
} host;

static void send(uint32_t now)
{
	if (host.link != remappr_host_link_active() ||
	    host.own_class != remappr_host_link_own_class()) {
		host.link = remappr_host_link_active();
		host.own_class = remappr_host_link_own_class();
		host.owed |= host.known && memcmp(host.shown, at_rest, sizeof(at_rest)) != 0;
		host.known = false; /* another host, or one that starts over */
		host.backoff_ms = 0U;
	}
	if (memcmp(merged, at_rest, sizeof(at_rest)) != 0) {
		due_in(now, LOOK_MS); /* the host may change under a held state */
	}
	if (host.known && memcmp(merged, host.shown, sizeof(merged)) == 0) {
		host.backoff_ms = 0U;
		return;
	}
	if (host.backoff_ms != 0U && now - host.tried_ms < host.backoff_ms &&
	    memcmp(merged, host.tried, sizeof(merged)) == 0) {
		due_in(now, host.backoff_ms - (now - host.tried_ms));
		return;
	}

	const int err = remappr_host_link_gamepad(merged);

	host.link = remappr_host_link_active(); /* the arbiter may have switched for it */
	if (err == 0 || err == -ENOTSUP || err == -ENODEV) {
		/* Sent, or a link that has no gamepad and never will. */
		memcpy(host.shown, merged, sizeof(merged));
		host.known = true;
		host.owed = false;
		host.backoff_ms = 0U;
		return;
	}
	if (host.backoff_ms == 0U && err != -EAGAIN) {
		LOG_WRN("gamepad: report refused (%d)", err);
	}
	host.backoff_ms = (host.backoff_ms == 0U) ? RETRY_MIN_MS
						  : MIN(2U * host.backoff_ms, RETRY_MAX_MS);
	host.tried_ms = now;
	memcpy(host.tried, merged, sizeof(merged));
	/* A host that never had anything held needs no telling that nothing is. */
	if (host.known || host.owed || memcmp(merged, at_rest, sizeof(at_rest)) != 0) {
		due_in(now, host.backoff_ms);
	}
}

void remappr_coord_gamepad(const uint8_t report[REMAPPR_JOY_REPORT_LEN])
{
	memcpy(own, report, sizeof(own));
}

void remappr_coord_gamepad_run(void)
{
	const uint32_t now = k_uptime_get_32();

	timed = false;
	merge(now);
	send(now);
}

uint32_t remappr_coord_gamepad_wait_us(uint32_t wait)
{
	if (!timed) {
		return wait;
	}
	const int32_t left = (int32_t)(next_ms - k_uptime_get_32());

	return (left <= 0) ? 0U : MIN(wait, (uint32_t)left * 1000U);
}
