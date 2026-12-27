/*
 * Coordinator merge of full-state usages: a follower's Consumer or System
 * Control record carries the one usage it holds (0 on release). The last press
 * owns the channel, and only its owner's release clears the host. Keys are kept
 * per source, so one member's release never clears another's.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include "kb_internal.h"

#define VOL_UP   0x00E9U
#define VOL_DOWN 0x00EAU
#define MUTE     0x00E2U
#define SLEEP    0x0082U
#define WAKE     0x0083U

#define NODE_A 2U
#define NODE_B 3U

#define KEY_A     0x04U
#define KEY_LCTRL 0xE0U

/* ---- Stubs for what kb_sinks.c reaches outside this test ---- */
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

struct remappr_engine *node_engine_get(void)
{
	static struct remappr_engine engine;

	return &engine;
}

/* ---- Scenarios ---- */
static void reset_state(void *fixture)
{
	ARG_UNUSED(fixture);
	is_main = true;
	kb_coordinator_apply_local_consumer(0U);
	kb_coordinator_apply_local_sysctrl(0U);
	kb_coordinator_reset_remote();
	host_consumer = 0U;
	host_sysctrl = 0U;
	consumer_reports = 0U;
}

ZTEST(kb_coordinator, test_other_source_release_keeps_held_consumer)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, VOL_UP, "B's release cleared A's held usage");

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
}

ZTEST(kb_coordinator, test_other_source_release_keeps_held_sysctrl)
{
	kb_coordinator_apply_remote_sysctrl(NODE_A, SLEEP);
	kb_coordinator_apply_remote_sysctrl(NODE_B, 0U);
	zassert_equal(host_sysctrl, SLEEP, "B's release cleared A's held usage");

	kb_coordinator_apply_remote_sysctrl(NODE_A, 0U);
	zassert_equal(host_sysctrl, 0U);
}

ZTEST(kb_coordinator, test_last_press_owns_without_refire)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_consumer(NODE_B, VOL_DOWN);
	zassert_equal(host_consumer, VOL_DOWN);

	kb_coordinator_apply_remote_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, 0U, "the older usage was sent again");
	consumer_reports = 0U;

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(consumer_reports, 0U, "a non-owner release reached the host");
}

ZTEST(kb_coordinator, test_new_press_replaces_lost_release)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP); /* its 0 never arrives */

	kb_coordinator_apply_remote_consumer(NODE_B, VOL_DOWN);
	kb_coordinator_apply_remote_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, 0U, "the stale usage survived a new press");
}

ZTEST(kb_coordinator, test_older_source_release_keeps_winner)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_consumer(NODE_B, VOL_DOWN);
	consumer_reports = 0U;

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, VOL_DOWN);
	zassert_equal(consumer_reports, 0U, "an unchanged winner was re-sent");
}

ZTEST(kb_coordinator, test_repeated_record_keeps_owner)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP); /* a resync */
	zassert_equal(host_consumer, VOL_UP);

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
}

ZTEST(kb_coordinator, test_same_usage_held_by_two_sources)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_consumer(NODE_B, VOL_UP);

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, VOL_UP);

	kb_coordinator_apply_remote_consumer(NODE_B, 0U);
	zassert_equal(host_consumer, 0U);
}

ZTEST(kb_coordinator, test_local_and_remote_share_the_channel)
{
	kb_coordinator_apply_local_consumer(MUTE);
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	zassert_equal(host_consumer, VOL_UP);

	kb_coordinator_apply_local_consumer(0U);
	zassert_equal(host_consumer, VOL_UP, "the local release cleared A");

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
}

/* A demotion re-emits the forward value, so a local release has to update it even
 * when another source owns the host channel. */
ZTEST(kb_coordinator, test_local_usage_tracked_for_forwarding)
{
	kb_coordinator_apply_local_consumer(MUTE);
	kb_coordinator_apply_local_sysctrl(SLEEP);
	zassert_equal(tracked_consumer, MUTE);
	zassert_equal(tracked_sysctrl, SLEEP);

	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_local_consumer(0U);
	kb_coordinator_apply_local_sysctrl(0U);
	zassert_equal(tracked_consumer, 0U, "a stale press would replay on demotion");
	zassert_equal(tracked_sysctrl, 0U, "a stale press would replay on demotion");
}

ZTEST(kb_coordinator, test_kinds_are_independent)
{
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_sysctrl(NODE_A, WAKE);

	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U);
	zassert_equal(host_sysctrl, WAKE);
}

ZTEST(kb_coordinator, test_reset_releases_remote_owner)
{
	kb_coordinator_apply_local_consumer(MUTE);
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_sysctrl(NODE_A, SLEEP);

	kb_coordinator_reset_remote();
	zassert_equal(host_consumer, 0U, "reset left a remote usage on the host");
	zassert_equal(host_sysctrl, 0U, "reset left a remote usage on the host");
}

ZTEST(kb_coordinator, test_reset_keeps_local_owner)
{
	kb_coordinator_apply_local_consumer(MUTE);
	consumer_reports = 0U;

	kb_coordinator_reset_remote();
	zassert_equal(host_consumer, MUTE);
	zassert_equal(consumer_reports, 0U, "reset touched a local hold");
}

ZTEST(kb_coordinator, test_reset_on_demotion_releases_local)
{
	kb_coordinator_apply_local_consumer(MUTE);

	is_main = false; /* now forwards upstream: nothing stays on this host link */
	kb_coordinator_reset_remote();
	zassert_equal(host_consumer, 0U);

	is_main = true;
	kb_coordinator_apply_remote_consumer(NODE_A, VOL_UP);
	kb_coordinator_apply_remote_consumer(NODE_A, 0U);
	zassert_equal(host_consumer, 0U, "a stale local usage came back");
}

/* A re-plugged member comes back under a new short-id. Its old slot must be free
 * by then, or the table fills and two members end up sharing one. */
ZTEST(kb_coordinator, test_replug_frees_the_key_slot)
{
	uint8_t id = NODE_A;

	for (int i = 0; i < 20; i++, id++) {
		kb_coordinator_apply_remote(id, KEY_A, true);
		kb_coordinator_apply_remote(id, KEY_LCTRL, true);
		/* Unplugged: node_bus releases what it held. */
		kb_coordinator_apply_remote(id, KEY_A, false);
		zassert_equal(host_kbd.modifiers, BIT(0), "a held modifier lost its slot");
		kb_coordinator_apply_remote(id, KEY_LCTRL, false);
		zassert_equal(host_kbd.modifiers, 0U);
	}

	const uint8_t one = id;
	const uint8_t two = id + 1U;

	kb_coordinator_apply_remote(one, KEY_A, true);
	kb_coordinator_apply_remote(two, KEY_A, true);
	kb_coordinator_apply_remote(one, KEY_A, false);
	zassert_true(host_key_down(KEY_A), "one member's release cleared another's key");
	kb_coordinator_apply_remote(two, KEY_A, false);
	zassert_false(host_key_down(KEY_A), "the last release must clear the key");

	kb_coordinator_apply_remote(one, KEY_LCTRL, true);
	kb_coordinator_apply_remote(two, KEY_LCTRL, true);
	kb_coordinator_apply_remote(two, KEY_LCTRL, false);
	zassert_equal(host_kbd.modifiers, BIT(0), "one member cleared another's modifier");
	kb_coordinator_apply_remote(one, KEY_LCTRL, false);
	zassert_equal(host_kbd.modifiers, 0U);
}

/* The same for the usages: each comes from a member the coordinator has not seen. */
ZTEST(kb_coordinator, test_replug_frees_the_channel)
{
	for (uint8_t id = NODE_A; id < NODE_A + 20U; id++) {
		kb_coordinator_apply_remote_consumer(id, VOL_UP);
		kb_coordinator_apply_remote_sysctrl(id, SLEEP);
		zassert_equal(host_consumer, VOL_UP);
		zassert_equal(host_sysctrl, SLEEP);
		kb_coordinator_apply_remote_consumer(id, 0U);
		kb_coordinator_apply_remote_sysctrl(id, 0U);
		zassert_equal(host_consumer, 0U);
		zassert_equal(host_sysctrl, 0U);
	}
}

/* A role change forgets every member's keys, and none of the node's own. */
ZTEST(kb_coordinator, test_reset_forgets_member_keys)
{
	struct remappr_kbd_state own = {.modifiers = BIT(1)};

	remappr_kbd_set_key(&own, KEY_A + 1U, true);
	engine_report(NULL, &own);
	kb_coordinator_apply_remote(NODE_A, KEY_A, true);
	kb_coordinator_apply_remote(NODE_B, KEY_LCTRL, true);
	zassert_equal(host_kbd.modifiers, BIT(0) | BIT(1));

	kb_coordinator_reset_remote();
	engine_report(NULL, &own); /* the next report, whatever sends it */
	zassert_mem_equal(&host_kbd, &own, sizeof(own));

	/* Their late releases find nothing. */
	kb_coordinator_apply_remote(NODE_A, KEY_A, false);
	kb_coordinator_apply_remote(NODE_B, KEY_LCTRL, false);
	zassert_mem_equal(&host_kbd, &own, sizeof(own));

	engine_report(NULL, &(struct remappr_kbd_state){0});
}

ZTEST_SUITE(kb_coordinator, NULL, NULL, reset_state, NULL, NULL);
