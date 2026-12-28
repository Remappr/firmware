/*
 * What the coordinator's host gets of several gamepads: its own and its members'
 * (docs/plans/universal-device-model.md §9.2).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log_backend.h>
#include <zephyr/ztest.h>

#include <remappr/app_loop.h>
#include <remappr/byte_order.h>
#include <remappr/cluster_coord.h>
#include <remappr/host_link.h>
#include <remappr/joystick.h>
#include <remappr/node_bus.h>

#include "cluster_gamepad.h"

#define A 2U
#define B 3U
#define X 0
#define Y 1

#define SILENT_MS                                                                                  \
	((IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FAILOVER) ? 2500 : 1000) + 500)

/* ---- the host link -------------------------------------------------------- */

static struct remappr_joy_report shown; /* what the host has */
static int reports, tries;
static int64_t shown_ms; /* when it got that */
static int refuse; /* the error every report gets */
static struct {
	const struct remappr_hid_sink *active;
	uint8_t own_class;
} link_now;
static const struct remappr_hid_sink usb, dongle;
static void (*during_report)(void);

int remappr_host_link_gamepad(const uint8_t *r)
{
	tries++;
	if (during_report != NULL) {
		void (*const f)(void) = during_report;

		during_report = NULL;
		f();
	}
	if (refuse != 0) {
		return refuse;
	}
	reports++;
	shown_ms = k_uptime_get();
	shown.buttons = rd_u32(&r[0]);
	shown.hat = r[4];
	for (int i = 0; i < 6; i++) {
		shown.axis[i] = (int16_t)rd_u16(&r[5 + 2 * i]);
	}
	return 0;
}

const struct remappr_hid_sink *remappr_host_link_active(void)
{
	return link_now.active;
}

uint8_t remappr_host_link_own_class(void)
{
	return link_now.own_class;
}

/* ---- the node bus --------------------------------------------------------- */

static remappr_node_bus_fn_report_cb sink;
static bool is_main = true;
static int wakes;

void remappr_node_bus_set_fn_report_sink(remappr_node_bus_fn_report_cb cb)
{
	sink = cb;
}

bool remappr_node_bus_is_main(void)
{
	return is_main;
}

void remappr_app_loop_wake(void)
{
	wakes++;
}

/* ---- the log -------------------------------------------------------------- */

static int warnings;

static void count_warning(const struct log_backend *const backend, union log_msg_generic *msg)
{
	ARG_UNUSED(backend);
	warnings += log_msg_get_level(&msg->log) == LOG_LEVEL_WRN;
}

static void count_panic(const struct log_backend *const backend)
{
	ARG_UNUSED(backend);
}

static const struct log_backend_api counter_api = {.process = count_warning, .panic = count_panic};
LOG_BACKEND_DEFINE(counter, counter_api, true);

/* ---- the run loop --------------------------------------------------------- */

static int passes;

/* @p ms of the run loop: it sleeps as long as it is told, or until it is woken. */
static void loop_ms(int32_t ms)
{
	const int64_t end = k_uptime_get() + ms;

	remappr_coord_gamepad_run();
	passes++;
	while (k_uptime_get() < end) {
		const uint32_t left = (uint32_t)(end - k_uptime_get()) * 1000U;
		const uint32_t wait = remappr_coord_gamepad_wait_us(left);

		k_sleep(K_USEC(MAX(wait, 1000U)));
		remappr_coord_gamepad_run();
		passes++;
	}
}

/* @p what happens @p ms from now, while the loop sleeps: nothing wakes it for that. */
static void (*happens)(void);
static int64_t happened_ms;

static void happen(struct k_timer *t)
{
	ARG_UNUSED(t);
	happened_ms = k_uptime_get();
	happens();
}
static K_TIMER_DEFINE(later, happen, NULL);

static void in_ms(int32_t ms, void (*what)(void))
{
	happens = what;
	k_timer_start(&later, K_MSEC(ms), K_NO_WAIT);
}

/* The host heard of it at most @p ms after it happened, not at the end of the loop. */
#define HEARD_WITHIN(ms)                                                                           \
	zassert_true(shown_ms >= happened_ms && shown_ms - happened_ms <= (ms),                    \
		     "the host heard %lld ms after it", shown_ms - happened_ms)

/* ---- gamepads ------------------------------------------------------------- */

static struct remappr_joy_report pads[256]; /* by short-id; 0 is the node's own */

static void send(uint8_t src)
{
	uint8_t data[REMAPPR_JOY_REPORT_LEN];
	const struct remappr_fn_report r = {.fn = REMAPPR_FN_REPORT_GAMEPAD,
					    .len = sizeof(data), .data = data};

	remappr_joy_report_encode(&pads[src], data);
	if (src == 0U) {
		remappr_coord_gamepad(data);
	} else {
		sink(src, &r);
	}
}

static void put(uint8_t src)
{
	send(src);
	loop_ms(1);
}

static void buttons(uint8_t src, uint32_t b)
{
	pads[src].buttons = b;
	put(src);
}

static void hat(uint8_t src, uint8_t h)
{
	pads[src].hat = h;
	put(src);
}

static void axis(uint8_t src, int a, int v)
{
	pads[src].axis[a] = (int16_t)v;
	put(src);
}

/* @p ms with @p n members repeating what they hold, as the bus does. */
static void hold(int32_t ms, uint8_t a, uint8_t b)
{
	for (; ms > 0; ms -= 250) {
		if (a != 0U) {
			send(a);
		}
		if (b != 0U) {
			send(b);
		}
		loop_ms(MIN(ms, 250));
	}
}

static bool host_at_rest(void)
{
	static const struct remappr_joy_report rest = {.hat = REMAPPR_JOY_HAT_CENTRED};

	return shown.buttons == 0U && shown.hat == rest.hat &&
	       memcmp(shown.axis, rest.axis, sizeof(rest.axis)) == 0;
}

static void change_role(bool main)
{
	is_main = main;
	remappr_coord_gamepad_role();
	loop_ms(1);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	refuse = 0;
	during_report = NULL;
	k_timer_stop(&later);
	for (size_t i = 0; i < ARRAY_SIZE(pads); i++) {
		pads[i] = (struct remappr_joy_report){.hat = REMAPPR_JOY_HAT_CENTRED};
	}
	link_now.active = &usb;
	link_now.own_class = 3U;
	remappr_coord_gamepad_start();
	zassert_not_null(sink);
	change_role(true); /* no members */
	send(0U);
	loop_ms(600);
	zassert_true(host_at_rest());
	reports = tries = passes = wakes = warnings = 0;
}
ZTEST_SUITE(cluster_gamepad, NULL, NULL, before, NULL, NULL);

/* ---- merging -------------------------------------------------------------- */

ZTEST(cluster_gamepad, test_one_member_is_followed_exactly)
{
	buttons(A, 5U);
	zassert_equal(shown.buttons, 5U);
	axis(A, X, 40); /* also below the threshold: there is nobody else */
	zassert_equal(shown.axis[X], 40);
	axis(A, X, -32767);
	zassert_equal(shown.axis[X], -32767);
	axis(A, X, -32700);
	zassert_equal(shown.axis[X], -32700);
	hat(A, 3U);
	zassert_equal(shown.hat, 3U);
	hat(A, 8U);
	buttons(A, 0U);
	axis(A, X, 0);
	zassert_true(host_at_rest());
}

ZTEST(cluster_gamepad, test_buttons_are_held_by_whoever_holds_them)
{
	buttons(A, 1U);
	buttons(B, 3U);
	buttons(0U, 4U);
	zassert_equal(shown.buttons, 7U);
	buttons(A, 0U);
	zassert_equal(shown.buttons, 7U);
	buttons(B, 2U);
	zassert_equal(shown.buttons, 6U);
	buttons(B, 0U);
	buttons(0U, 0U);
	zassert_equal(shown.buttons, 0U);
}

ZTEST(cluster_gamepad, test_hats_merge_like_buttons)
{
	hat(A, 0U); /* up */
	hat(B, 2U); /* right */
	zassert_equal(shown.hat, 1U);
	hat(0U, 4U); /* down: up and down cancel */
	zassert_equal(shown.hat, 2U);
	hat(B, 6U); /* left */
	zassert_equal(shown.hat, 6U);
	hat(A, 8U);
	hat(B, 8U);
	hat(0U, 8U);
	zassert_equal(shown.hat, 8U);

	/* Off the scale: a member can send any byte. */
	for (int h = 9; h <= UINT8_MAX; h++) {
		uint8_t data[REMAPPR_JOY_REPORT_LEN] = {[4] = (uint8_t)h};
		const struct remappr_fn_report r = {.fn = REMAPPR_FN_REPORT_GAMEPAD,
						    .len = sizeof(data), .data = data};

		sink(A, &r);
		loop_ms(1);
		zassert_equal(shown.hat, 8U, "hat %d", h);
	}
}

/* ---- who has an axis ------------------------------------------------------ */

ZTEST(cluster_gamepad, test_the_last_that_moved_has_the_axis)
{
	axis(A, X, 20000);
	hold(500, A, 0U);
	axis(B, X, -10000);
	zassert_equal(shown.axis[X], -10000);
	axis(B, X, -10010); /* followed exactly now */
	zassert_equal(shown.axis[X], -10010);
	hold(500, A, B);
	axis(A, X, 25000);
	zassert_equal(shown.axis[X], 25000);
	/* Each axis on its own. */
	axis(B, Y, 5000);
	zassert_equal(shown.axis[X], 25000);
	zassert_equal(shown.axis[Y], 5000);
}

ZTEST(cluster_gamepad, test_jitter_never_takes_an_axis)
{
	axis(A, X, 20000);
	axis(B, X, 900); /* a stick that rests off centre */
	for (int i = 0; i < 400; i++) {
		axis(B, X, 500 + ((i & 1) ? 900 : 0));
		if (i % 100 == 0) {
			send(A);
		}
		zassert_equal(shown.axis[X], 20000, "at %d", i);
	}
}

ZTEST(cluster_gamepad, test_a_slow_push_takes_an_axis)
{
	int at = 0;

	axis(A, X, -20000);
	hold(500, A, 0U);
	for (int v = 0; v <= 3000 && at == 0; v += 50) {
		axis(B, X, v);
		loop_ms(20);
		if (shown.axis[X] == v) {
			at = v;
		}
		if (v % 500 == 0) {
			send(A);
		}
	}
	zassert_within(at, 1050, 50, "taken at %d", at);
}

/* Two sticks at once: one has the axis, all the way. */
ZTEST(cluster_gamepad, test_two_at_once_do_not_flicker)
{
	int turns = 0;
	bool was_a = true;

	axis(A, X, 20000);
	for (int i = 0; i < 300; i++) {
		pads[A].axis[X] = (int16_t)(20000 + ((i * 400) % 8000));
		pads[B].axis[X] = (int16_t)(-20000 - ((i * 700) % 8000));
		send(A);
		send(B);
		loop_ms(5);

		const bool is_a = shown.axis[X] > 0;

		turns += is_a != was_a;
		was_a = is_a;
	}
	zassert_equal(turns, 0, "the axis went back and forth %d times", turns);

	/* Both stop. What B did while A had the axis is over: nothing jumps later. */
	hold(1000, A, B);
	zassert_true(shown.axis[X] > 0, "it jumped with nobody moving");
	axis(B, X, -32000);
	zassert_equal(shown.axis[X], -32000, "B may have it now");
}

/* The user's rule: a stick at exactly 0 gives its axis to one that is off centre. */
ZTEST(cluster_gamepad, test_a_centred_stick_gives_its_axis_away)
{
	axis(B, X, 12000);
	hold(500, B, 0U);
	axis(A, X, -20000);
	hold(500, A, B);
	zassert_equal(shown.axis[X], -20000);
	axis(A, X, 0);
	hold(500, B, 0U);
	zassert_equal(shown.axis[X], 12000);
	/* And takes it back with the next push. */
	axis(A, X, -3000);
	zassert_equal(shown.axis[X], -3000);
	/* Not to one that only jitters around its centre. */
	axis(B, X, 300);
	hold(500, A, B);
	axis(A, X, 0);
	hold(500, B, 0U);
	zassert_equal(shown.axis[X], 0);
}

/* A stick swept from one side to the other passes 0, and may rest there for a
 * moment in its deadzone: the parked one must not flash up. */
ZTEST(cluster_gamepad, test_a_sweep_through_the_centre_keeps_the_axis)
{
	axis(B, X, 30000);
	hold(500, B, 0U);
	for (int v = -20000; v <= 20000; v += 2000) {
		axis(A, X, v);
		loop_ms(v == 0 ? 100 : 10);
		zassert_equal(shown.axis[X], v);
	}
}

/* Letting go of a stick is not moving it: another one that is held keeps the axis. */
ZTEST(cluster_gamepad, test_a_stick_that_springs_home_takes_nothing)
{
	axis(A, X, 20000);
	hold(500, A, 0U);
	axis(B, X, -30000);
	hold(500, A, B);
	for (int turn = 0; turn < 3; turn++) {
		/* A is let go, at once or in the steps a poll catches. */
		for (int v = 15000; turn != 0 && v > 0; v -= 3000) {
			axis(A, X, v);
			loop_ms(10);
			zassert_equal(shown.axis[X], -30000, "turn %d at %d", turn, v);
		}
		axis(A, X, 0);
		zassert_equal(shown.axis[X], -30000, "turn %d at home", turn);
		hold(500, B, 0U);
		zassert_equal(shown.axis[X], -30000, "turn %d after it", turn);
		/* Out again, and B once more. */
		axis(A, X, 20000);
		zassert_equal(shown.axis[X], 20000);
		hold(500, A, B);
		axis(B, X, -32000);
		hold(500, A, B);
		axis(B, X, -30000);
		hold(500, A, B);
		zassert_equal(shown.axis[X], -30000);
	}
}

/* What a poll catches of a stick let go: it springs through its centre, swings to the
 * other side by up to a fifth of its travel, and rests. */
static void let_go(uint8_t src, int a, const int *way, size_t n, int32_t step_ms, int must_show)
{
	for (size_t i = 0; i < n; i++) {
		axis(src, a, way[i]);
		zassert_equal(shown.axis[a], must_show, "at %d, step %zu", way[i], i);
		loop_ms(step_ms);
		zassert_equal(shown.axis[a], must_show, "after %d, step %zu", way[i], i);
	}
	hold(600, B, 0U);
	zassert_equal(shown.axis[a], must_show, "when it had come to rest");
}

ZTEST(cluster_gamepad, test_a_released_stick_overshoots)
{
	static const int fine[] = {15000, 9000, 3000, -2500, -6000, -6500, -4000,
				   -1200, 1500, 1100, 300,  0};
	static const int through_0[] = {12000, 0, -5000, -6500, 0, 1800, 0};
	static const int one_jump[] = {-6500, 0};
	static const int dead_zone[] = {0, 0, 0, -6500, -3000, 0, 0, 1500, 0};
	static const struct {
		const int *way;
		size_t n;
	} ways[] = {{fine, ARRAY_SIZE(fine)},
		    {through_0, ARRAY_SIZE(through_0)},
		    {one_jump, ARRAY_SIZE(one_jump)},
		    {dead_zone, ARRAY_SIZE(dead_zone)}};

	for (size_t w = 0; w < ARRAY_SIZE(ways); w++) {
		for (int side = -1; side <= 1; side += 2) {
			int way[16];

			for (size_t i = 0; i < ways[w].n; i++) {
				way[i] = side * ways[w].way[i];
			}
			axis(A, X, side * 25000);
			hold(500, A, B);
			/* B has the axis, by a push of its own, over on either side. */
			axis(B, X, -side * 10000);
			hold(500, A, B);
			axis(B, X, -side * 30000);
			hold(500, A, B);
			let_go(A, X, way, ways[w].n, 5, -side * 30000);
			axis(B, X, 0);
			hold(500, A, B);
		}
	}
}

/* Two let go at once under a third that is held: each has its own way home. */
ZTEST(cluster_gamepad, test_two_released_sticks_overshoot)
{
	static const int way[] = {8000, 0, -5000, -3000, 0};

	axis(A, X, 25000);
	hold(500, A, 0U);
	axis(0U, X, 25000);
	hold(500, A, 0U);
	axis(B, X, -30000);
	hold(500, A, B);
	for (size_t i = 0; i < ARRAY_SIZE(way); i++) {
		axis(A, X, way[i]);
		axis(0U, X, way[i]);
		loop_ms(5);
		zassert_equal(shown.axis[X], -30000, "at %d", way[i]);
	}
}

/* The owner's own swing is followed, as if it were alone, and the held one gets the
 * axis once, after it. */
ZTEST(cluster_gamepad, test_the_owners_overshoot)
{
	static const int way[] = {15000, 4000, -5000, -6500, -2000, 1500, 0};

	axis(B, X, -30000);
	hold(500, B, 0U);
	axis(A, X, 25000);
	hold(500, A, B);
	for (size_t i = 0; i < ARRAY_SIZE(way); i++) {
		axis(A, X, way[i]);
		zassert_equal(shown.axis[X], way[i]);
		loop_ms(5);
		zassert_equal(shown.axis[X], way[i], "taken in the middle of the swing");
	}
	reports = 0;
	hold(1000, B, 0U);
	zassert_equal(shown.axis[X], -30000);
	zassert_equal(reports, 1, "it went back and forth");
}

/* Across on purpose: at once, also with a value of the swing's size on the way. */
ZTEST(cluster_gamepad, test_a_flick_across_is_a_move)
{
	axis(A, X, 25000);
	hold(500, A, 0U);
	axis(B, X, 30000);
	hold(500, A, B);
	axis(A, X, -9000);
	zassert_equal(shown.axis[X], -9000);

	hold(500, A, B);
	axis(B, X, 10000);
	hold(500, A, B);
	axis(A, X, 5000);
	axis(A, X, 0);
	axis(A, X, 4000);
	zassert_equal(shown.axis[X], 10000);
	axis(A, X, 12000);
	zassert_equal(shown.axis[X], 12000);
}

/* Moved gently to the other side and left there: a move, after the wait. */
ZTEST(cluster_gamepad, test_a_gentle_move_across)
{
	int64_t from;

	axis(A, X, 25000);
	hold(500, A, 0U);
	axis(B, X, 30000);
	hold(500, A, B);
	from = k_uptime_get();
	axis(A, X, 0); /* a poll may catch it here */
	axis(A, X, -5000);
	zassert_equal(shown.axis[X], 30000);
	loop_ms(400);
	zassert_equal(shown.axis[X], -5000);
	zassert_within(shown_ms - from, 252, 4, "after %lld ms", shown_ms - from);

	/* From rest there is no swing: a small push is one at once. */
	axis(A, X, 0);
	hold(1000, A, B);
	zassert_equal(shown.axis[X], 30000);
	axis(A, X, -5000);
	zassert_equal(shown.axis[X], -5000);
}

/* It lets go while the owner is still moving, and swings after it stopped. */
ZTEST(cluster_gamepad, test_an_overshoot_after_the_owner_stopped)
{
	axis(A, X, 25000);
	hold(500, A, 0U);
	axis(B, X, -20000);
	hold(500, A, B);
	axis(B, X, -30000);
	loop_ms(245);
	axis(A, X, 0); /* the owner is not still yet */
	zassert_equal(shown.axis[X], -30000);
	loop_ms(10);
	axis(A, X, -5000);
	zassert_equal(shown.axis[X], -30000, "it is still on its way home");
	axis(A, X, 0);
	hold(500, A, B);
	zassert_equal(shown.axis[X], -30000);
}

/* A throttle has no spring: pulled back and left there, it was moved. */
ZTEST(cluster_gamepad, test_a_throttle_pulled_back_takes_the_axis)
{
	axis(B, X, 30000);
	hold(500, B, 0U);
	axis(A, X, -20000);
	hold(500, A, B);
	zassert_equal(shown.axis[X], -20000);
	axis(B, X, 20000);
	zassert_equal(shown.axis[X], -20000);
	loop_ms(260);
	zassert_equal(shown.axis[X], 20000);
}

/* A stick that started back, went out again and later springs home: a new way back. */
ZTEST(cluster_gamepad, test_a_wobble_is_not_the_way_back)
{
	axis(A, X, 20000);
	hold(500, A, 0U);
	axis(B, X, -30000);
	hold(500, A, B);
	axis(A, X, 18000);
	axis(A, X, 20000);
	hold(1000, A, B);
	for (int v = 15000; v >= 0; v -= 3000) {
		axis(A, X, v);
		zassert_equal(shown.axis[X], -30000, "at %d", v);
	}
	/* The same when the owner moved in between. */
	axis(A, Y, 20000);
	hold(500, A, B);
	axis(B, Y, -20000);
	hold(500, A, B);
	axis(A, Y, 18000);
	axis(B, Y, -24000);
	loop_ms(1);
	axis(A, Y, 16000);
	hold(1000, A, B);
	axis(B, Y, -30000);
	hold(500, A, B);
	for (int v = 12000; v >= 0; v -= 3000) {
		axis(A, Y, v);
		zassert_equal(shown.axis[Y], -30000, "at %d", v);
	}
}

/* A slow way home under an owner that has just stopped: still a way home. */
ZTEST(cluster_gamepad, test_the_way_back_starts_after_the_owner)
{
	axis(A, X, 20000);
	hold(500, A, 0U);
	axis(B, X, -20000);
	hold(500, A, B);
	pads[A].axis[X] = 18000;
	send(A);
	remappr_coord_gamepad_run();
	pads[B].axis[X] = -24000;
	send(B);
	for (int v = 16900; v > 0; v -= 1100) {
		pads[A].axis[X] = (int16_t)v;
		send(A);
		remappr_coord_gamepad_run(); /* one pass a step */
		zassert_equal(shown.axis[X], -24000, "at %d", v);
		k_sleep(K_MSEC(20));
	}
}

/* Both within one pass of the loop: the one that went further. */
ZTEST(cluster_gamepad, test_two_moves_in_one_pass)
{
	axis(0U, X, 3000);
	loop_ms(500);
	pads[A].axis[X] = 30000;
	pads[B].axis[X] = 5000;
	send(A);
	send(B);
	loop_ms(1);
	zassert_equal(shown.axis[X], 30000);
}

/* What waits for its time gets it, also when other passes come in between. */
ZTEST(cluster_gamepad, test_an_axis_changes_hands_on_time)
{
	int64_t from;

	axis(B, X, 30000);
	hold(500, B, 0U);
	axis(A, X, -20000);
	hold(500, A, B);
	from = k_uptime_get();
	axis(B, X, 20000);
	loop_ms(200);
	send(A);
	loop_ms(300);
	zassert_equal(shown.axis[X], 20000);
	zassert_within(shown_ms - from, 251, 3, "a throttle after %lld ms", shown_ms - from);

	hold(500, A, B);
	from = k_uptime_get();
	axis(B, X, 0);
	loop_ms(200);
	send(A);
	loop_ms(300);
	zassert_equal(shown.axis[X], -20000);
	zassert_within(shown_ms - from, 251, 3, "given away after %lld ms", shown_ms - from);
}

/* ---- leaving -------------------------------------------------------------- */

ZTEST(cluster_gamepad, test_a_member_leaves)
{
	pads[A] = (struct remappr_joy_report){.buttons = 3U, .hat = 2U, .axis = {9000, 100}};
	pads[B] = (struct remappr_joy_report){.buttons = 2U, .hat = 8U, .axis = {-4000, 0}};
	pads[0] = (struct remappr_joy_report){.buttons = 0U, .hat = 8U, .axis = {2000, 0}};
	put(0U);
	put(B);
	hold(500, B, 0U);
	put(A);
	hold(500, A, B);
	zassert_equal(shown.buttons, 3U);
	zassert_equal(shown.axis[X], 9000);

	wakes = 0;
	remappr_coord_gamepad_left(A);
	zassert_equal(wakes, 1, "the loop sleeps on");
	loop_ms(1);
	zassert_equal(shown.buttons, 2U, "B holds this one too");
	zassert_equal(shown.hat, 8U);
	zassert_equal(shown.axis[X], -4000, "the one further off centre");
	zassert_equal(shown.axis[Y], 0);

	remappr_coord_gamepad_left(B);
	loop_ms(1);
	zassert_equal(shown.buttons, 0U);
	zassert_equal(shown.axis[X], 2000);
	remappr_coord_gamepad_left(B); /* once more, and one that never was */
	remappr_coord_gamepad_left(77U);
	loop_ms(1);
	axis(0U, X, 0);
	zassert_true(host_at_rest());
}

/* The last thing the host hears is the gamepad at rest, also when it is busy. */
ZTEST(cluster_gamepad, test_neutral_is_the_last_word)
{
	pads[A] = (struct remappr_joy_report){.buttons = 1U, .hat = 0U, .axis = {9000}};
	put(A);
	zassert_false(host_at_rest());
	refuse = -EAGAIN;
	remappr_coord_gamepad_left(A);
	loop_ms(700);
	zassert_false(host_at_rest());
	refuse = 0;
	loop_ms(1100);
	zassert_true(host_at_rest(), "the host still has the stick over");
	reports = passes = 0;
	loop_ms(5000);
	zassert_equal(reports, 0);
	zassert_true(passes <= 3, "%d passes with nothing to do", passes);
}

/* A short-id that comes back is another member's. */
ZTEST(cluster_gamepad, test_a_new_member_in_an_old_place)
{
	axis(A, X, 20000);
	axis(0U, X, 5000);
	remappr_coord_gamepad_left(A);
	pads[9].axis[X] = 700;
	put(9U); /* before the loop saw the other one go */
	zassert_equal(shown.axis[X], 5000, "it inherited the axis");
}

/* The new one starts from the centre: what it holds is a move. */
ZTEST(cluster_gamepad, test_a_new_member_holds_the_same)
{
	axis(A, X, 20000);
	hold(500, A, 0U);
	axis(0U, X, 5000);
	loop_ms(500);
	remappr_coord_gamepad_left(A);
	loop_ms(1);
	wakes = 0;
	pads[9].axis[X] = 20000;
	send(9U);
	zassert_equal(wakes, 1, "the same state in the same place, and still news");
	loop_ms(1);
	zassert_equal(shown.axis[X], 20000);
}

/* Nor is the new one on the way home that the old one was. */
ZTEST(cluster_gamepad, test_a_new_member_is_not_on_its_way_home)
{
	axis(A, X, 25000);
	hold(500, A, 0U);
	axis(0U, X, -30000);
	hold(500, A, 0U);
	axis(A, X, 0);
	remappr_coord_gamepad_left(A);
	loop_ms(1);
	axis(9U, X, 5000);
	zassert_equal(shown.axis[X], 5000);
}

/* ---- silence -------------------------------------------------------------- */

/* Its last report was lost, or it restarted: it does not repeat what it held. */
ZTEST(cluster_gamepad, test_silence_lets_go)
{
	pads[A] = (struct remappr_joy_report){.buttons = 1U, .hat = 8U, .axis = {9000}};
	put(A);
	hold(1000, A, 0U);
	loop_ms(SILENT_MS - 400);
	zassert_equal(shown.buttons, 1U, "the bus itself still waits for it");
	loop_ms(700);
	zassert_true(host_at_rest());
	/* It was only slow: its next repeat brings all of it back. */
	put(A);
	zassert_equal(shown.buttons, 1U);
	zassert_equal(shown.axis[X], 9000);
}

/* Two hats that cancel show the host nothing, and still one of them is waited for. */
ZTEST(cluster_gamepad, test_silence_behind_a_cancelled_hat)
{
	hat(0U, 2U);
	hat(A, 6U);
	zassert_equal(shown.hat, 8U);

	const int64_t from = k_uptime_get();

	loop_ms(10000);
	zassert_equal(shown.hat, 2U);
	zassert_true(shown_ms - from <= SILENT_MS + 260, "after %lld ms", shown_ms - from);
}

/* A member at rest says nothing for hours, and still has its place. */
ZTEST(cluster_gamepad, test_silence_at_rest_is_normal)
{
	buttons(A, 1U);
	buttons(A, 0U);
	passes = 0;
	loop_ms(60000);
	zassert_true(passes <= 3, "%d passes with nothing held", passes);
	buttons(A, 1U);
	zassert_equal(shown.buttons, 1U);
}

/* This node itself stood still (a config going to flash): no member was silent. */
ZTEST(cluster_gamepad, test_own_stall_is_no_silence)
{
	int before_stall;

	buttons(A, 1U);
	hold(500, A, 0U);
	before_stall = reports;
	k_sleep(K_MSEC(SILENT_MS + 2000));
	remappr_coord_gamepad_run(); /* before the bus thread read what piled up */
	zassert_equal(shown.buttons, 1U);
	send(A);
	loop_ms(100);
	zassert_equal(reports, before_stall, "the button was let go in between");
	/* The first pass after a long sleep, for a report that woke it, is no stall. */
	buttons(A, 0U);
	k_sleep(K_SECONDS(20));
	buttons(A, 1U);
	zassert_equal(shown.buttons, 1U);
	loop_ms(SILENT_MS + 300);
	zassert_equal(shown.buttons, 0U);
}

/* ---- the host ------------------------------------------------------------- */

ZTEST(cluster_gamepad, test_a_refusal_is_retried_calmly)
{
	refuse = -EAGAIN;
	buttons(A, 1U);
	tries = passes = 0;
	hold(3000, A, 0U);
	zassert_true(tries >= 5 && tries <= 25, "%d tries in 3 s", tries);
	zassert_true(passes <= 60, "%d passes in 3 s", passes);
	/* It changes while the host refuses: that is what comes in the end. */
	buttons(A, 2U);
	buttons(A, 6U);
	refuse = 0;
	hold(1100, A, 0U);
	zassert_equal(shown.buttons, 6U);
	zassert_equal(reports, 1);

	/* A state that came and went meanwhile leaves nothing owed. */
	refuse = -EAGAIN;
	buttons(A, 7U);
	buttons(A, 6U);
	refuse = 0;
	hold(1100, A, 0U);
	zassert_equal(reports, 1);
	zassert_equal(shown.buttons, 6U);
}

/* A busy host that is back: the first retries come fast. */
ZTEST(cluster_gamepad, test_a_short_refusal_costs_little)
{
	refuse = -EAGAIN;
	buttons(A, 1U);
	loop_ms(5);
	refuse = 0;
	loop_ms(30);
	zassert_equal(shown.buttons, 1U);
}

static void host_reads(void)
{
	refuse = 0;
}

/* The retry comes by itself, and a new state does not wait for it. */
ZTEST(cluster_gamepad, test_a_retry_needs_nobody)
{
	refuse = -EAGAIN;
	pads[A].buttons = 1U;
	send(A);
	in_ms(5, host_reads);
	loop_ms(400);
	zassert_equal(shown.buttons, 1U);
	HEARD_WITHIN(20);

	refuse = -EAGAIN;
	buttons(A, 2U);
	hold(3000, A, 0U); /* now it asks once a second */
	refuse = 0;
	buttons(A, 3U);
	zassert_equal(shown.buttons, 3U, "the new state waited for the old one's turn");
}

/* A link that carries no gamepad (the radio over a coprocessor) is not asked again
 * and again, and the next link gets the state. */
ZTEST(cluster_gamepad, test_a_link_without_a_gamepad)
{
	link_now.active = &dongle;
	link_now.own_class = 2U;
	refuse = -ENOTSUP;
	buttons(A, 1U);
	hold(1000, A, 0U);
	zassert_true(tries <= 2, "%d tries", tries);
	refuse = 0;
	link_now.active = &usb;
	link_now.own_class = 3U;
	hold(300, A, 0U);
	zassert_equal(shown.buttons, 1U);
}

/* The arbiter put the old link to rest and the new one knows nothing: the held state
 * goes there without anything moving. The same for a link that went and came back. */
ZTEST(cluster_gamepad, test_a_new_link_gets_what_is_held)
{
	buttons(A, 1U);
	shown = (struct remappr_joy_report){.hat = 8U};
	link_now.active = &dongle; /* the keyboard's report switched it */
	link_now.own_class = 2U;
	hold(300, A, 0U);
	zassert_equal(shown.buttons, 1U, "the dongle's host");

	shown = (struct remappr_joy_report){.hat = 8U};
	refuse = -EAGAIN;
	link_now.own_class = 0U; /* the host is gone, the arbiter has not looked */
	hold(1000, A, 0U);
	refuse = 0;
	link_now.own_class = 2U;
	hold(300, A, 0U);
	zassert_equal(shown.buttons, 1U, "the same link, a host that starts over");
	reports = 0;
	hold(1000, A, 0U);
	zassert_equal(reports, 0, "once is enough");
}

static void to_the_dongle(void)
{
	shown = (struct remappr_joy_report){.hat = 8U};
	refuse = 0;
	link_now.active = &dongle;
}

static void usb_is_back(void)
{
	refuse = 0;
	link_now.own_class = 3U;
}

/* Nobody wakes the loop when the link changes, and no member repeats: the node's own
 * button is held. USB stays the best link by class, but its host stopped reading. */
ZTEST(cluster_gamepad, test_a_new_link_is_noticed)
{
	buttons(0U, 1U);
	in_ms(1000, to_the_dongle);
	loop_ms(5000);
	zassert_equal(shown.buttons, 1U);
	HEARD_WITHIN(250);

	/* And at once when the old one had refused for long. */
	link_now.active = &usb;
	refuse = -EAGAIN;
	buttons(0U, 2U);
	loop_ms(4000);
	in_ms(400, to_the_dongle); /* its next turn is a while off */
	loop_ms(3000);
	zassert_equal(shown.buttons, 2U);
	HEARD_WITHIN(250);
}

/* The arbiter switches while it takes the report: that host has it already. */
static void switches(void)
{
	link_now.active = &dongle;
}

ZTEST(cluster_gamepad, test_a_switch_by_the_report_itself)
{
	during_report = switches;
	buttons(A, 1U);
	hold(1000, A, 0U);
	zassert_equal(reports, 1);
}

/* Let go while the host slept: it wakes with the button as it had it. */
ZTEST(cluster_gamepad, test_let_go_while_the_host_slept)
{
	buttons(A, 1U);
	link_now.own_class = 0U;
	refuse = -EAGAIN;
	loop_ms(300);
	buttons(A, 0U);
	loop_ms(5000);
	zassert_equal(shown.buttons, 1U);
	k_sleep(K_MSEC(1100)); /* no retry left over from before */
	in_ms(100, usb_is_back);
	loop_ms(5000);
	zassert_true(host_at_rest());
	HEARD_WITHIN(1000);
}

/* No host at all, nothing held: nothing to do. */
ZTEST(cluster_gamepad, test_no_host_no_work)
{
	link_now.active = NULL;
	link_now.own_class = 0U;
	refuse = -EAGAIN;
	loop_ms(10);
	passes = 0;
	loop_ms(10000);
	zassert_true(passes <= 3, "%d passes", passes);
}

/* ---- threads -------------------------------------------------------------- */

static void arrives(void)
{
	pads[A].buttons = 6U;
	send(A);
}

/* A report that comes in while the loop is busy sending the one before it. */
ZTEST(cluster_gamepad, test_a_report_during_a_merge)
{
	during_report = arrives;
	buttons(A, 1U);
	zassert_true(wakes >= 2, "nobody woke the loop for the second one");
	loop_ms(1);
	zassert_equal(shown.buttons, 6U);

	/* And one that leaves in that moment. */
	during_report = arrives;
	buttons(A, 1U);
	remappr_coord_gamepad_left(A);
	loop_ms(1);
	zassert_true(host_at_rest());
}

static K_THREAD_STACK_DEFINE(bus_stack, 2048);
static struct k_thread bus;

static void bus_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (int i = 1; i <= 500; i++) {
		/* Both halves of the state say the same number. */
		pads[A].buttons = (uint32_t)i;
		pads[A].axis[X] = (int16_t)i;
		send(A);
		k_sleep(K_MSEC(1));
	}
}

ZTEST(cluster_gamepad, test_the_bus_thread_beside_the_loop)
{
	(void)k_thread_create(&bus, bus_stack, K_THREAD_STACK_SIZEOF(bus_stack), bus_fn, NULL,
			      NULL, NULL, 5, 0, K_NO_WAIT);
	for (int i = 0; i < 520; i++) {
		loop_ms(1);
		zassert_equal((int)shown.buttons, shown.axis[X], "half of one state");
	}
	(void)k_thread_join(&bus, K_FOREVER);
	zassert_equal(shown.buttons, 500U);
}

/* A repeat changes nothing and wakes nobody. */
ZTEST(cluster_gamepad, test_a_repeat_wakes_nobody)
{
	buttons(A, 1U);
	wakes = 0;
	send(A);
	zassert_equal(wakes, 0);
}

/* ---- the rest ------------------------------------------------------------- */

ZTEST(cluster_gamepad, test_a_fifth_gamepad_waits)
{
	for (uint8_t id = 10; id < 14; id++) {
		buttons(id, BIT(id));
	}
	zassert_equal(warnings, 0);
	for (int i = 0; i < 20; i++) {
		buttons(14U, BIT(14) + i);
		buttons(15U, 1U); /* and a sixth */
	}
	zassert_equal(shown.buttons, 0x3C00U);
	zassert_equal(warnings, 1, "%d warnings", warnings);
	remappr_coord_gamepad_left(11U);
	buttons(14U, BIT(14));
	zassert_equal(shown.buttons, 0x7400U, "0x%x", shown.buttons);
	buttons(15U, 1U);
	zassert_equal(warnings, 2, "full again");
}

/* Not the coordinator any more: the members are another's now, its own state stays. */
ZTEST(cluster_gamepad, test_role_change)
{
	buttons(0U, 1U);
	pads[A] = (struct remappr_joy_report){.buttons = 2U, .hat = 8U, .axis = {9000}};
	put(A);
	zassert_equal(shown.buttons, 3U);
	change_role(false);
	zassert_equal(shown.buttons, 1U);
	zassert_equal(shown.axis[X], 0);
	buttons(0U, 5U);
	zassert_equal(shown.buttons, 5U);
	change_role(true);
	zassert_equal(shown.buttons, 5U);
	put(A);
	zassert_equal(shown.buttons, 7U);
}
