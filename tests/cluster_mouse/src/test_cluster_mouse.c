/*
 * D5 part 3 (docs/plans/universal-device-model.md §9.2): a mouse member types through
 * a keyboard coordinator. The member half is the real cluster forwarder and
 * uplink sink (subsys/remappr/cluster); the coordinator half is the keyboard's
 * real node-bus input sink and pointer accumulator. A stubbed node bus carries
 * each submitted record from one to the other, stamped with the member's
 * source id; the host link is a stub that sums the coordinator's reports.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/ztest.h>

#include <string.h>

#include <remappr/behavior_table.h>
#include <remappr/cluster_coord.h>
#include <remappr/cluster_fwd.h>
#include <remappr/host_link.h>
#include <remappr/hid_sink.h>
#include <remappr/mouse.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>

#include "kb_internal.h"
#include "node_input.h"

LOG_MODULE_REGISTER(remappr_cluster, LOG_LEVEL_INF);

#define MOUSE_SRC 5U
#define KBD_SRC   6U

/* Small on purpose: one entry per motion record would overrun it at once. */
K_MSGQ_DEFINE(node_input_msgq, sizeof(struct node_input_event), 4, 4);

/* ---- Stubbed node bus: the member's records reach the coordinator's sink ---- */
static remappr_node_bus_input_cb coord_sink;
static bool link_up;
static uint32_t parent_caps;
static uint32_t sent[16];          /* records the bus took, by kind */
static bool sent_pressed_new_kind; /* a MOTION / SCROLL record with pressed=1 */

void remappr_node_bus_set_input_sink(remappr_node_bus_input_cb cb, void *user)
{
	ARG_UNUSED(user);
	coord_sink = cb;
}

int remappr_node_bus_init(void)
{
	return 0;
}

int remappr_node_bus_submit_input_aged(const struct remappr_input_event *ev, uint32_t age_us)
{
	ARG_UNUSED(age_us);
	if (!link_up) {
		return -EAGAIN;
	}

	struct remappr_input_event rx = *ev;

	rx.src = MOUSE_SRC;
	sent[rx.kind & 0xFU]++;
	if ((rx.kind == REMAPPR_INPUT_MOTION || rx.kind == REMAPPR_INPUT_SCROLL) && rx.pressed) {
		sent_pressed_new_kind = true;
	}
	coord_sink(&rx, NULL);
	return 0;
}

bool remappr_node_bus_is_main(void)
{
	return false; /* the member's view; the coordinator half never asks */
}

uint16_t remappr_node_bus_my_short_id(void)
{
	return link_up ? MOUSE_SRC : 0U;
}

uint32_t remappr_node_bus_upstream_caps(void)
{
	return parent_caps;
}

bool remappr_cluster_coordinator_major_ok(void)
{
	return true;
}

int remappr_config_decode_cluster_mode(const uint8_t *buf, size_t len, uint8_t *out)
{
	ARG_UNUSED(buf);
	ARG_UNUSED(len);
	ARG_UNUSED(out);
	return -1;
}

/* ---- Stubbed host links ---- */
static const struct remappr_hid_sink *uplink;
static struct {
	int32_t dx, dy, wheel, hwheel;
	uint8_t buttons;
	uint32_t reports;
	int32_t dx_at_release; /* host.dx when the buttons last went to none */
} host;

int remappr_host_link_register(const struct remappr_hid_sink *sink)
{
	uplink = sink;
	return 0;
}

void remappr_host_link_mouse(const struct remappr_radio_mouse *r)
{
	host.dx += r->dx;
	host.dy += r->dy;
	host.wheel += r->wheel;
	host.hwheel += r->hwheel;
	if (host.buttons != 0U && r->buttons == 0U) {
		host.dx_at_release = host.dx; /* this report's motion counts as before */
	}
	host.buttons = r->buttons;
	host.reports++;
}

const struct remappr_mouse_config *kb_mouse_config(void)
{
	return NULL;
}

/* kb_pointer.c tells the engine the pointer moved (&autolayer); no keymap here. */
struct remappr_engine *node_engine_get(void)
{
	static struct remappr_engine engine;

	return &engine;
}

void node_engine_pointer_active(uint16_t idle_ms)
{
	ARG_UNUSED(idle_ms);
}

uint32_t now_us(void)
{
	return 0U;
}

/* The coordinator's key merge: only that a release reports matters here. */
static uint32_t key_reports;

int remappr_host_link_submit(const struct remappr_kbd_state *state)
{
	ARG_UNUSED(state);
	key_reports++;
	return 0;
}

void remappr_host_link_consumer(uint16_t usage)
{
	ARG_UNUSED(usage);
}

void remappr_host_link_sysctrl(uint16_t usage)
{
	ARG_UNUSED(usage);
}

/* ---- Harness ---- */

/* One member report through the uplink, as the arbiter would: only while the
 * uplink is ready, else the member types alone (counted). */
static uint32_t alone_reports;

static void member_report(uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel, int8_t hwheel)
{
	const struct remappr_radio_mouse r = {
		.buttons = buttons, .dx = dx, .dy = dy, .wheel = wheel, .hwheel = hwheel,
	};

	if (!uplink->ready()) {
		alone_reports++;
		return;
	}
	(void)uplink->mouse(&r);
}

/* The coordinator's run-loop pass: the queued pointer edges (keyboard.c's
 * node_input_remote), then the pointer tick. */
static void coord_pass(void)
{
	struct node_input_event ev;

	while (k_msgq_get(&node_input_msgq, &ev, K_NO_WAIT) == 0) {
		zassert_equal(ev.route, NODE_INPUT_REMOTE);
		zassert_equal(ev.code, REMAPPR_KB_POINTER_CODE);
		remappr_coord_run(ev.value);
	}
	kb_pointer_tick();
}

/* The member's run loop until nothing is owed: one retry per pass. */
static uint32_t drain_member(void)
{
	uint32_t passes = 0U;

	while (remappr_cluster_fwd_pending()) {
		remappr_cluster_fwd_retry();
		coord_pass();
		zassert_true(++passes < 100U, "member never drained");
	}
	return passes;
}

static void send_remote(uint8_t src, uint8_t kind, uint16_t input_id, bool pressed)
{
	const struct remappr_input_event ev = {
		.kind = kind, .pressed = pressed, .src = src, .input_id = input_id,
	};

	coord_sink(&ev, NULL);
}

static void *suite_setup(void)
{
	zassert_ok(kb_node_bus_start());
	remappr_cluster_uplink_register();
	zassert_not_null(coord_sink);
	zassert_not_null(uplink);
	zassert_not_null(uplink->mouse, "the mouse member's uplink takes pointer reports");
	zassert_is_null(uplink->set_key, "and no keyboard reports");
	return NULL;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	link_up = true;
	parent_caps = REMAPPR_NODE_CAP_MOTION;
	k_msgq_purge(&node_input_msgq);
	/* Coordinated again, then release whatever a test left held. */
	(void)remappr_cluster_uplink_poll();
	member_report(0U, 0, 0, 0, 0);
	(void)drain_member();
	coord_pass();
	memset(&host, 0, sizeof(host));
	memset(sent, 0, sizeof(sent));
	sent_pressed_new_kind = false;
	alone_reports = 0U;
	key_reports = 0U;
}

ZTEST(cluster_mouse, test_motion_carries_remainder)
{
	member_report(0U, 300, -200, 0, 0);
	zassert_equal(sent[REMAPPR_INPUT_MOTION], 1U, "one MOTION record per report");
	zassert_true(remappr_cluster_fwd_pending(), "the remainder is owed");

	coord_pass();
	zassert_equal(host.dx, 127);
	zassert_equal(host.dy, -128);

	(void)drain_member();
	zassert_equal(sent[REMAPPR_INPUT_MOTION], 3U, "300 = 127 + 127 + 46");
	zassert_equal(host.dx, 300, "no motion lost");
	zassert_equal(host.dy, -200);
	zassert_false(sent_pressed_new_kind, "MOTION goes with pressed=0");
}

ZTEST(cluster_mouse, test_remainder_joins_next_report)
{
	member_report(0U, 200, 0, 0, 0);
	member_report(0U, 10, 5, 0, 0); /* carried 73 + 10 fits one record */
	coord_pass();
	zassert_equal(sent[REMAPPR_INPUT_MOTION], 2U);
	zassert_equal(host.dx, 210);
	zassert_equal(host.dy, 5);
	zassert_false(remappr_cluster_fwd_pending());
}

ZTEST(cluster_mouse, test_scroll)
{
	member_report(0U, 0, 0, 3, -1);
	coord_pass();
	zassert_equal(sent[REMAPPR_INPUT_SCROLL], 1U);
	zassert_equal(sent[REMAPPR_INPUT_MOTION], 0U, "no motion, no MOTION record");
	zassert_equal(host.wheel, 3);
	zassert_equal(host.hwheel, -1);
	zassert_false(sent_pressed_new_kind, "SCROLL goes with pressed=0");
}

ZTEST(cluster_mouse, test_button_edges)
{
	member_report(BIT(0) | BIT(2), 0, 0, 0, 0);
	zassert_equal(sent[REMAPPR_INPUT_POINTER], 2U, "one edge per changed button");
	coord_pass();
	zassert_equal(host.buttons, BIT(0) | BIT(2));

	member_report(BIT(0) | BIT(2), 4, 0, 0, 0); /* held: no new edge */
	zassert_equal(sent[REMAPPR_INPUT_POINTER], 2U);

	member_report(BIT(2), 0, 0, 0, 0);
	zassert_equal(sent[REMAPPR_INPUT_POINTER], 3U);
	coord_pass();
	zassert_equal(host.buttons, BIT(2));
	zassert_equal(host.dx, 4);
}

ZTEST(cluster_mouse, test_buttons_per_source)
{
	/* The coordinator's own key holds button 1. */
	kb_pointer_action(REMAPPR_MOUSE_KEY, 0U, true, 0U);
	member_report(BIT(0), 0, 0, 0, 0);
	member_report(0U, 0, 0, 0, 0);
	coord_pass();
	zassert_equal(host.buttons, BIT(0), "the member's release cleared a local hold");

	/* A keyboard follower's forwarded button, released by the mouse. */
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 1U, true);
	member_report(BIT(1), 0, 0, 0, 0);
	member_report(0U, 0, 0, 0, 0);
	coord_pass();
	zassert_equal(host.buttons, BIT(0) | BIT(1), "one source released another's button");

	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 1U, false);
	kb_pointer_action(REMAPPR_MOUSE_KEY, 0U, false, 0U);
	coord_pass();
	zassert_equal(host.buttons, 0U);
}

ZTEST(cluster_mouse, test_parent_without_motion_cap_runs_alone)
{
	parent_caps = 0U; /* a coordinator built without the HID mouse interface */
	(void)remappr_cluster_uplink_poll();
	zassert_false(remappr_cluster_uplink_active());

	member_report(BIT(0), 50, 0, 1, 0);
	zassert_equal(alone_reports, 1U, "the member types on its own host link");
	zassert_equal(sent[REMAPPR_INPUT_POINTER] + sent[REMAPPR_INPUT_MOTION] +
			      sent[REMAPPR_INPUT_SCROLL], 0U, "nothing went to the parent");
	zassert_false(remappr_cluster_fwd_pending());

	parent_caps = REMAPPR_NODE_CAP_MOTION;
	zassert_true(remappr_cluster_uplink_poll(), "a parent with cap 13 coordinates it");
	member_report(0U, 7, 0, 0, 0);
	coord_pass();
	zassert_equal(host.dx, 7);
}

ZTEST(cluster_mouse, test_refused_record_keeps_its_motion)
{
	link_up = false; /* the bus refuses, the uplink stays up (hysteresis) */
	(void)uplink->mouse(&(struct remappr_radio_mouse){.buttons = BIT(0), .dx = 40});
	zassert_equal(sent[REMAPPR_INPUT_MOTION] + sent[REMAPPR_INPUT_POINTER], 0U);
	zassert_true(remappr_cluster_fwd_pending());

	link_up = true;
	(void)drain_member();
	zassert_equal(host.dx, 40);
	zassert_equal(host.buttons, BIT(0));
}

ZTEST(cluster_mouse, test_motion_flood_keeps_key_releases)
{
	/* A member's motion flood never takes a queue entry ... */
	for (int i = 0; i < 1000; i++) {
		send_remote(MOUSE_SRC, REMAPPR_INPUT_MOTION, 0x0101U, false);
	}
	zassert_equal(k_msgq_num_used_get(&node_input_msgq), 0U, "motion queued per record");

	/* ... so a key release and a button release behind it both land. */
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 0U, true);
	send_remote(KBD_SRC, REMAPPR_INPUT_KEY, 0x04U, false);
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 0U, false);
	zassert_equal(key_reports, 1U);
	zassert_equal(k_msgq_num_used_get(&node_input_msgq), 2U);

	coord_pass();
	zassert_equal(host.dx, 1000, "the flood is one summed move");
	zassert_equal(host.dy, 1000);
	zassert_equal(host.buttons, 0U, "no stuck button");
}

ZTEST(cluster_mouse, test_carry_is_bounded)
{
	member_report(0U, 30000, -30000, 0, 0); /* far past what the link drains */
	(void)drain_member();
	coord_pass();
	zassert_equal(host.dx, 4 * 127, "the excess past four records is dropped");
	zassert_equal(host.dy, -4 * 127);
	zassert_false(remappr_cluster_fwd_pending(), "nothing left to drain");
}

ZTEST(cluster_mouse, test_release_waits_for_queued_motion)
{
	member_report(BIT(0), 400, 0, 0, 0); /* press with no backlog: goes at once */
	coord_pass();
	zassert_equal(host.buttons, BIT(0));

	member_report(0U, 0, 0, 0, 0); /* 273 still owed: the release waits */
	coord_pass();
	zassert_equal(host.buttons, BIT(0), "released before the drag's motion");

	(void)drain_member();
	coord_pass();
	zassert_equal(host.buttons, 0U);
	zassert_equal(host.dx_at_release, 400, "every count of the drag came first");
}

ZTEST(cluster_mouse, test_steady_flood_does_not_starve_release)
{
	member_report(BIT(0), 0, 0, 0, 0);
	for (int i = 0; i < 10; i++) {
		member_report(BIT(0), 300, 0, 0, 0); /* faster than one record drains */
		coord_pass();
	}
	member_report(0U, 300, 0, 0, 0);
	for (int i = 0; i < 6 && host.buttons != 0U; i++) {
		member_report(0U, 300, 0, 0, 0); /* the flood goes on */
		coord_pass();
	}
	zassert_equal(host.buttons, 0U, "motion after the release held it back");
}

ZTEST(cluster_mouse, test_cancelled_motion_frees_the_release)
{
	member_report(BIT(0), 400, 0, 0, 0);
	coord_pass();
	member_report(0U, -273, 0, 0, 0); /* the backlog cancels out */
	coord_pass();
	zassert_equal(host.buttons, 0U, "a release waited on motion that netted to zero");
	zassert_false(remappr_cluster_fwd_pending());
}

/* What node_bus_roster.c does on a runtime role change. */
static void role_changed(uint8_t role)
{
	STRUCT_SECTION_FOREACH(remappr_node_bus_role_observer, o) {
		o->changed(role);
	}
}

ZTEST(cluster_mouse, test_demotion_releases_remote_state)
{
	member_report(BIT(1), 0, 0, 0, 0);
	kb_pointer_action(REMAPPR_MOUSE_KEY, 0U, true, 0U);
	coord_pass();
	zassert_equal(host.buttons, BIT(0) | BIT(1));

	send_remote(MOUSE_SRC, REMAPPR_INPUT_MOTION, 0x0505U, false); /* pending */
	send_remote(MOUSE_SRC, REMAPPR_INPUT_SCROLL, 0x0100U, false);

	role_changed(0U); /* demoted to follower */
	coord_pass();
	zassert_equal(host.buttons, BIT(0), "a member's button stayed held, or ours was dropped");
	zassert_equal(host.dx, 0, "motion from before the demotion was sent");
	zassert_equal(host.dy, 0);
	zassert_equal(host.wheel, 0, "scroll from before the demotion was sent");

	kb_pointer_action(REMAPPR_MOUSE_KEY, 0U, false, 0U);
	coord_pass();
	zassert_equal(host.buttons, 0U);
}

#define MOVE_RIGHT ((REMAPPR_MOUSE_MOVE << 8) | REMAPPR_MDIR_RIGHT)
#define SCROLL_UP  ((REMAPPR_MOUSE_SCROLL << 8) | REMAPPR_MDIR_UP)

/* Whether a held direction still moves or scrolls the pointer, over a few ticks. */
static bool keeps_going(void)
{
	coord_pass();

	const int32_t x = host.dx;
	const int32_t wheel = host.wheel;

	for (int i = 0; i < 20; i++) {
		k_sleep(K_MSEC(CONFIG_REMAPPR_KB_TICK_MS));
		coord_pass();
	}
	return host.dx != x || host.wheel != wheel;
}

/* A role change comes with no releases from the members: what they held must stop. */
ZTEST(cluster_mouse, test_role_change_stops_held_directions)
{
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, MOVE_RIGHT, true);
	send_remote(MOUSE_SRC, REMAPPR_INPUT_POINTER, SCROLL_UP, true);
	zassert_true(keeps_going());

	role_changed(0U);
	zassert_false(keeps_going(), "the pointer moves on with nobody holding a key");
	zassert_false(kb_pointer_busy(), "the run loop ticks on for nothing");

	/* Our own direction is none of theirs. */
	kb_pointer_action(REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, true, 0U);
	role_changed(1U);
	zassert_true(keeps_going(), "our own direction was dropped");
	kb_pointer_action(REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, false, 0U);
	zassert_false(keeps_going());
}

/* Two members, or a member and this node, hold the same direction: it goes on until
 * the last one lets go. */
ZTEST(cluster_mouse, test_direction_is_held_per_source)
{
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, MOVE_RIGHT, true);
	send_remote(MOUSE_SRC, REMAPPR_INPUT_POINTER, MOVE_RIGHT, true);
	zassert_true(keeps_going());
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, MOVE_RIGHT, false);
	zassert_true(keeps_going(), "one member's release stopped the other's");

	kb_pointer_action(REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, true, 0U);
	send_remote(MOUSE_SRC, REMAPPR_INPUT_POINTER, MOVE_RIGHT, false);
	zassert_true(keeps_going(), "a member's release stopped our own");
	kb_pointer_action(REMAPPR_MOUSE_MOVE, REMAPPR_MDIR_RIGHT, false, 0U);
	zassert_false(keeps_going());
}

ZTEST(cluster_mouse, test_axis_is_dropped)
{
	send_remote(MOUSE_SRC, REMAPPR_INPUT_AXIS, 0x1234U, false); /* joystick: D5 defers */
	coord_pass();
	zassert_equal(host.reports, 0U);
	zassert_equal(k_msgq_num_used_get(&node_input_msgq), 0U);
}

/* A re-plugged mouse has a new short-id each time: more of them than there are button
 * slots, and never one held for good. */
ZTEST(cluster_mouse, test_replug_frees_the_button_slot)
{
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 2U, true);
	for (uint8_t id = 20U; id < 60U; id++) {
		send_remote(id, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 0U, true);
		coord_pass();
		zassert_equal(host.buttons, BIT(0) | BIT(2));
		send_remote(id, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 0U, false);
		coord_pass();
		zassert_equal(host.buttons, BIT(2));
	}
	send_remote(KBD_SRC, REMAPPR_INPUT_POINTER, (REMAPPR_MOUSE_KEY << 8) | 2U, false);
	coord_pass();
	zassert_equal(host.buttons, 0U);
}

ZTEST_SUITE(cluster_mouse, NULL, suite_setup, before, NULL, NULL);
