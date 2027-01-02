/*
 * Coordinator merge of full-state usages: a follower's Consumer or System
 * Control record carries the one usage it holds (0 on release). The last press
 * owns the channel, and only its owner's release clears the host. Keys are kept
 * per source, so one member's release never clears another's.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/cluster_coord.h>
#include <remappr/cluster_fwd.h>
#include <remappr/hid_report.h>
#include <remappr/host_link.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>

#define VOL_UP   0x00E9U
#define VOL_DOWN 0x00EAU
#define MUTE     0x00E2U
#define SLEEP    0x0082U
#define WAKE     0x0083U

#define NODE_A 2U
#define NODE_B 3U

#define KEY_A     0x04U
#define KEY_LCTRL 0xE0U

/* ---- Stubs for what cluster_coord.c reaches outside this test ---- */
static uint16_t host_consumer;
static uint16_t host_sysctrl;
static uint32_t consumer_reports;
static bool is_main = true;

void remappr_host_link_consumer(uint16_t usage)
{
	host_consumer = usage;
	consumer_reports++;
}

void remappr_host_link_sysctrl(uint16_t usage)
{
	host_sysctrl = usage;
}

bool remappr_node_bus_is_main(void)
{
	return is_main;
}

static uint16_t tracked_consumer;
static uint16_t tracked_sysctrl;

void remappr_cluster_fwd_track_consumer(uint16_t usage)
{
	tracked_consumer = usage;
}

void remappr_cluster_fwd_track_sysctrl(uint16_t usage)
{
	tracked_sysctrl = usage;
}

static struct remappr_kbd_state host_kbd;

bool remappr_host_link_replay_pending(void)
{
	return false;
}

int remappr_host_link_submit(const struct remappr_kbd_state *state)
{
	host_kbd = *state;
	return 0;
}

void remappr_cluster_fwd_kbd(const struct remappr_kbd_state *state)
{
	ARG_UNUSED(state);
}

static bool host_key_down(uint8_t usage)
{
	return (host_kbd.bitmap[usage / 8U] & BIT(usage % 8U)) != 0U;
}

void remappr_cluster_fwd_consumer(uint16_t usage)
{
	ARG_UNUSED(usage);
}

void remappr_cluster_fwd_sysctrl(uint16_t usage)
{
	ARG_UNUSED(usage);
}

void remappr_cluster_fwd_reset(void)
{
}

/* ---- The node bus: a member's records, and a role change ---- */
static remappr_node_bus_input_cb sink;

void remappr_node_bus_set_input_sink(remappr_node_bus_input_cb cb, void *user)
{
	ARG_UNUSED(user);
	sink = cb;
}

static void member_sends(uint8_t src, uint8_t kind, uint16_t input_id, bool pressed)
{
	sink(&(struct remappr_input_event){
		.kind = kind, .pressed = pressed, .src = src, .input_id = input_id}, NULL);
}

static void member_key(uint8_t src, uint8_t usage, bool pressed)
{
	member_sends(src, REMAPPR_INPUT_KEY, usage, pressed);
}

static void member_consumer(uint8_t src, uint16_t usage)
{
	member_sends(src, REMAPPR_INPUT_CONSUMER, usage, usage != 0U);
}

static void member_sysctrl(uint8_t src, uint16_t usage)
{
	member_sends(src, REMAPPR_INPUT_SYSCTRL, usage, usage != 0U);
}

static void role_changed(void)
{
	STRUCT_SECTION_FOREACH(remappr_node_bus_role_observer, o) {
		o->changed(is_main ? 1U : 0U);
	}
}

/* ---- Scenarios ---- */
static void *suite_setup(void)
{
	remappr_coord_start();
	zassert_not_null(sink);
	return NULL;
}

static void reset_state(void *fixture)
{
	ARG_UNUSED(fixture);
	is_main = true;
	remappr_coord_consumer(0U);
	remappr_coord_sysctrl(0U);
	role_changed();
	host_consumer = 0U;
	host_sysctrl = 0U;
	consumer_reports = 0U;
}

ZTEST(cluster_coord, test_other_source_release_keeps_held_consumer)
{
	member_consumer(NODE_A, VOL_UP);
	member_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, VOL_UP, "B's release cleared A's held usage");

	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
}

ZTEST(cluster_coord, test_other_source_release_keeps_held_sysctrl)
{
	member_sysctrl(NODE_A, SLEEP);
	member_sysctrl(NODE_B, 0U);
	zassert_equal(host_sysctrl, SLEEP, "B's release cleared A's held usage");

	member_sysctrl(NODE_A, 0U);
	zassert_equal(host_sysctrl, 0U);
}

ZTEST(cluster_coord, test_last_press_owns_without_refire)
{
	member_consumer(NODE_A, VOL_UP);
	member_consumer(NODE_B, VOL_DOWN);
	zassert_equal(host_consumer, VOL_DOWN);

	member_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, 0U, "the older usage was sent again");
	consumer_reports = 0U;

	member_consumer(NODE_A, 0U);
	zassert_equal(consumer_reports, 0U, "a non-owner release reached the host");
}

ZTEST(cluster_coord, test_new_press_replaces_lost_release)
{
	member_consumer(NODE_A, VOL_UP); /* its 0 never arrives */

	member_consumer(NODE_B, VOL_DOWN);
	member_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, 0U, "the stale usage survived a new press");
}

ZTEST(cluster_coord, test_older_source_release_keeps_winner)
{
	member_consumer(NODE_A, VOL_UP);
	member_consumer(NODE_B, VOL_DOWN);
	consumer_reports = 0U;

	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, VOL_DOWN);
	zassert_equal(consumer_reports, 0U, "an unchanged winner was re-sent");
}

ZTEST(cluster_coord, test_repeated_record_keeps_owner)
{
	member_consumer(NODE_A, VOL_UP);
	member_consumer(NODE_A, VOL_UP); /* a resync */
	zassert_equal(host_consumer, VOL_UP);

	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
}

ZTEST(cluster_coord, test_same_usage_held_by_two_sources)
{
	member_consumer(NODE_A, VOL_UP);
	member_consumer(NODE_B, VOL_UP);

	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, VOL_UP);

	member_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, 0U);
}

ZTEST(cluster_coord, test_local_and_remote_share_the_channel)
{
	remappr_coord_consumer(MUTE);
	member_consumer(NODE_A, VOL_UP);
	zassert_equal(host_consumer, VOL_UP);

	remappr_coord_consumer(0U);
	zassert_equal(host_consumer, VOL_UP, "the local release cleared A");

	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
}

/* A demotion re-emits the forward value, so a local release has to update it even
 * when another source owns the host channel. */
ZTEST(cluster_coord, test_local_usage_tracked_for_forwarding)
{
	remappr_coord_consumer(MUTE);
	remappr_coord_sysctrl(SLEEP);
	zassert_equal(tracked_consumer, MUTE);
	zassert_equal(tracked_sysctrl, SLEEP);

	member_consumer(NODE_A, VOL_UP);
	remappr_coord_consumer(0U);
	remappr_coord_sysctrl(0U);
	zassert_equal(tracked_consumer, 0U, "a stale press would replay on demotion");
	zassert_equal(tracked_sysctrl, 0U, "a stale press would replay on demotion");
}

ZTEST(cluster_coord, test_kinds_are_independent)
{
	member_consumer(NODE_A, VOL_UP);
	member_sysctrl(NODE_A, WAKE);

	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
	zassert_equal(host_sysctrl, WAKE);
}

ZTEST(cluster_coord, test_reset_releases_remote_owner)
{
	remappr_coord_consumer(MUTE);
	member_consumer(NODE_A, VOL_UP);
	member_sysctrl(NODE_A, SLEEP);

	role_changed();
	zassert_equal(host_consumer, 0U, "reset left a remote usage on the host");
	zassert_equal(host_sysctrl, 0U, "reset left a remote usage on the host");
}

ZTEST(cluster_coord, test_reset_keeps_local_owner)
{
	remappr_coord_consumer(MUTE);
	consumer_reports = 0U;

	role_changed();
	zassert_equal(host_consumer, MUTE);
	zassert_equal(consumer_reports, 0U, "reset touched a local hold");
}

ZTEST(cluster_coord, test_reset_on_demotion_releases_local)
{
	remappr_coord_consumer(MUTE);

	is_main = false; /* now forwards upstream: nothing stays on this host link */
	role_changed();
	zassert_equal(host_consumer, 0U);

	is_main = true;
	member_consumer(NODE_A, VOL_UP);
	member_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U, "a stale local usage came back");
}

/* A re-plugged member comes back under a new short-id. Its old slot must be free
 * by then, or the table fills and two members end up sharing one. */
ZTEST(cluster_coord, test_replug_frees_the_key_slot)
{
	uint8_t id = NODE_A;

	for (int i = 0; i < 20; i++, id++) {
		member_key(id, KEY_A, true);
		member_key(id, KEY_LCTRL, true);
		/* Unplugged: node_bus releases what it held. */
		member_key(id, KEY_A, false);
		zassert_equal(host_kbd.modifiers, BIT(0), "a held modifier lost its slot");
		member_key(id, KEY_LCTRL, false);
		zassert_equal(host_kbd.modifiers, 0U);
	}

	const uint8_t one = id;
	const uint8_t two = id + 1U;

	member_key(one, KEY_A, true);
	member_key(two, KEY_A, true);
	member_key(one, KEY_A, false);
	zassert_true(host_key_down(KEY_A), "one member's release cleared another's key");
	member_key(two, KEY_A, false);
	zassert_false(host_key_down(KEY_A), "the last release must clear the key");

	member_key(one, KEY_LCTRL, true);
	member_key(two, KEY_LCTRL, true);
	member_key(two, KEY_LCTRL, false);
	zassert_equal(host_kbd.modifiers, BIT(0), "one member cleared another's modifier");
	member_key(one, KEY_LCTRL, false);
	zassert_equal(host_kbd.modifiers, 0U);
}

/* The same for the usages: each comes from a member the coordinator has not seen. */
ZTEST(cluster_coord, test_replug_frees_the_channel)
{
	for (uint8_t id = NODE_A; id < NODE_A + 20U; id++) {
		member_consumer(id, VOL_UP);
		member_sysctrl(id, SLEEP);
		zassert_equal(host_consumer, VOL_UP);
		zassert_equal(host_sysctrl, SLEEP);
		member_consumer(id, 0U);
		member_sysctrl(id, 0U);
		zassert_equal(host_consumer, 0U);
		zassert_equal(host_sysctrl, 0U);
	}
}

/* A role change forgets every member's keys, and none of the node's own. */
ZTEST(cluster_coord, test_reset_forgets_member_keys)
{
	struct remappr_kbd_state own = {.modifiers = BIT(1)};

	remappr_kbd_set_key(&own, KEY_A + 1U, true);
	remappr_coord_kbd(&own);
	member_key(NODE_A, KEY_A, true);
	member_key(NODE_B, KEY_LCTRL, true);
	zassert_equal(host_kbd.modifiers, BIT(0) | BIT(1));

	role_changed();
	remappr_coord_kbd(&own); /* the next report, whatever sends it */
	zassert_mem_equal(&host_kbd, &own, sizeof(own));

	/* Their late releases find nothing. */
	member_key(NODE_A, KEY_A, false);
	member_key(NODE_B, KEY_LCTRL, false);
	zassert_mem_equal(&host_kbd, &own, sizeof(own));

	remappr_coord_kbd(&(struct remappr_kbd_state){0});
}

/* The host hears of it at once: this node may not type again for a while. */
ZTEST(cluster_coord, test_reset_releases_member_keys_on_the_host)
{
	struct remappr_kbd_state own = {.modifiers = BIT(1)};

	remappr_coord_kbd(&own);
	member_key(NODE_A, KEY_A, true);
	role_changed();
	zassert_mem_equal(&host_kbd, &own, sizeof(own));

	/* A follower of this build has no local host: nothing stays down there. */
	is_main = false;
	role_changed();
	zassert_mem_equal(&host_kbd, &(struct remappr_kbd_state){0}, sizeof(host_kbd));

	/* Back as the coordinator, a member's key joins what this node holds now, not
	 * what it held before. */
	own.modifiers = BIT(2);
	remappr_coord_kbd(&own);
	is_main = true;
	role_changed();
	member_key(NODE_A, KEY_A, true);
	remappr_kbd_set_key(&own, KEY_A, true);
	zassert_mem_equal(&host_kbd, &own, sizeof(own));
	member_key(NODE_A, KEY_A, false);
	remappr_coord_kbd(&(struct remappr_kbd_state){0});
}

ZTEST_SUITE(cluster_coord, NULL, suite_setup, reset_state, NULL, NULL);
