// pattern-check: skip — ztest fixtures for the cluster service ops.
/*
 * Cluster identity service (subsys/remappr/cluster): the CLUSTER-namespace ops
 * it wires (universal device model §7.1) and their rules, on a node-bus main
 * whose port never joins (so this node runs alone).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/cluster.h>
#include <remappr/cluster_ns.h>
#include <remappr/control.h>
#include <remappr/control_contributor.h>
#include <remappr/node_proto.h>
#include <remappr/node_uid.h>
#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY)
#include <remappr/identity.h>
#include <remappr/role.h>
#endif

static struct remappr_control ctrl;
#define OPS (ctrl.cluster_ops)
#define USR (ctrl.cluster_user)

static void *suite_setup(void)
{
	zassert_ok(remappr_cluster_init());
	remappr_control_contributors_wire(&ctrl);
	zassert_not_null(OPS, "the cluster service wires the CLUSTER ops");
	return NULL;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	if (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER_ID_LOCK)) {
		zassert_ok(OPS->set_id(USR, 0));
	}
	remappr_cluster_on_peer_side(0, NULL, false);
	remappr_cluster_set_side_count(0);
	(void)OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_NONE);
	remappr_cluster_on_member_left(5);
	remappr_cluster_on_member_left(6);

	struct remappr_cluster_event ev;

	while (remappr_cluster_event_take(&ev)) {
		/* start each test with no pending event */
	}
}

ZTEST_SUITE(cluster, NULL, suite_setup, before, NULL, NULL);

static struct remappr_cluster_info info(void)
{
	struct remappr_cluster_info i;

	OPS->info(USR, &i);
	return i;
}

ZTEST(cluster, test_alone_info)
{
	const struct remappr_cluster_info i = info();

	zassert_equal(i.mode, REMAPPR_CLUSTER_MODE_ALONE, "no link: alone");
	zassert_equal(i.member_count, 1);
	zassert_equal(i.my_short_id, 0, "the main's node-id");
	zassert_equal(i.coordinator, 0);
}

ZTEST(cluster, test_set_id)
{
	Z_TEST_SKIP_IFDEF(CONFIG_REMAPPR_CLUSTER_ID_LOCK);
	zassert_ok(OPS->set_id(USR, 0xABCDEF0123456789ULL));
	zassert_equal(info().id, 0xABCDEF0123456789ULL);
	zassert_equal(info().id_source, REMAPPR_CLUSTER_ID_APP);
	zassert_equal(remappr_cluster_id_get(), 0xABCDEF0123456789ULL);

	/* 0 clears it: the next coordinator mints or the node adopts again. */
	zassert_ok(OPS->set_id(USR, 0));
	zassert_equal(info().id, 0U);
	zassert_equal(info().id_source, REMAPPR_CLUSTER_ID_NONE);
}

ZTEST(cluster, test_set_side_self_only)
{
	zassert_ok(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_RIGHT));
	zassert_equal(info().my_side, REMAPPR_SIDE_RIGHT);

	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	zassert_equal(me.side_source, REMAPPR_SIDE_SRC_STORED);

	/* Another member goes through the relay (part 4); a bad side is refused. */
	zassert_equal(OPS->set_side(USR, 5, REMAPPR_SIDE_LEFT), -EINVAL);
	zassert_equal(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, 200), -EINVAL);
	zassert_equal(info().my_side, REMAPPR_SIDE_RIGHT, "unchanged");

	zassert_ok(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_NONE));
	zassert_equal(info().my_side, REMAPPR_SIDE_NONE);
}

ZTEST(cluster, test_split_mints_when_unlinked)
{
	Z_TEST_SKIP_IFDEF(CONFIG_REMAPPR_CLUSTER_ID_LOCK);
	zassert_ok(OPS->set_id(USR, 0x55));
	zassert_ok(OPS->split(USR, REMAPPR_CLUSTER_SELF));

	const uint64_t first = info().id;

	zassert_not_equal(first, 0U);
	zassert_not_equal(first, 0x55U, "a fresh id");
	zassert_equal(info().id_source, REMAPPR_CLUSTER_ID_MINTED);

	k_sleep(K_MSEC(2)); /* the mint seed includes uptime */
	zassert_ok(OPS->split(USR, REMAPPR_CLUSTER_SELF));
	zassert_not_equal(info().id, first, "every split mints anew");

	zassert_equal(OPS->split(USR, 7), -EINVAL, "another member: via the relay");
}

static void fill_member(struct remappr_hello *h, uint8_t tag)
{
	*h = (struct remappr_hello){
		.uid_len = 8, .uid = {tag, 2, 3, 4, 5, 6, 7, 8},
		.has_cluster = true, .function_bits = 0x08,
		.fw_major = 1, .fw_minor = 2, .fw_patch = 3,
		.has_side = true, .side = REMAPPR_SIDE_RIGHT,
	};
}

ZTEST(cluster, test_members_self_then_heard)
{
	struct remappr_cluster_member m[2];
	struct remappr_hello h;
	uint8_t uid[REMAPPR_NODE_UID_LEN];
	uint8_t total = 0;

	zassert_equal(OPS->members(USR, 0, m, 2, &total), 1);
	zassert_equal(total, 1, "alone: only this node");
	zassert_equal(m[0].link, REMAPPR_CLUSTER_LINK_SELF);
	zassert_ok(remappr_node_uid(uid));
	zassert_mem_equal(m[0].uid, uid, sizeof(uid), "this node's UID");
	zassert_equal(m[0].position_base, REMAPPR_CLUSTER_BASE_UNKNOWN);

	fill_member(&h, 0xA5);
	remappr_cluster_on_member(5, &h);
	remappr_cluster_on_member(5, &h); /* a re-HELLO updates, never duplicates */
	fill_member(&h, 0xA6);
	remappr_cluster_on_member(6, &h);

	zassert_equal(OPS->members(USR, 0, m, 2, &total), 2, "a full page");
	zassert_equal(total, 3);
	zassert_equal(m[1].short_id, 5);
	zassert_equal(m[1].uid[0], 0xA5);
	zassert_equal(m[1].side, REMAPPR_SIDE_RIGHT);
	zassert_equal(m[1].function_bits, 0x08);
	zassert_equal(m[1].fw_patch, 3);
	zassert_equal(m[1].link, REMAPPR_CLUSTER_LINK_NODE_BUS);
	zassert_equal(m[1].battery_soc, REMAPPR_CLUSTER_BATTERY_UNKNOWN);

	zassert_equal(OPS->members(USR, 2, m, 2, &total), 1, "the last page");
	zassert_equal(m[0].short_id, 6);
	zassert_equal(OPS->members(USR, 3, m, 2, &total), 0, "past the end");

	remappr_cluster_on_member_left(5);
	zassert_equal(OPS->members(USR, 1, m, 2, &total), 1);
	zassert_equal(total, 2);
	zassert_equal(m[0].short_id, 6, "the other one stays");
}

#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY) && REMAPPR_IDENTITY_NODES_MAX > 0
/* The coordinator's identity report lists its members (not itself), so a host
 * shows them without opening it; a member with no UID is left out. */
ZTEST(cluster, test_identity_lists_members)
{
	struct remappr_identity_node n[REMAPPR_IDENTITY_NODES_MAX];
	struct remappr_hello h;

	zassert_equal(remappr_identity_nodes(n, ARRAY_SIZE(n)), 0U, "alone: none");

	fill_member(&h, 0xA5); /* function bits 0x08: a pointer */
	remappr_cluster_on_member(5, &h);
	fill_member(&h, 0);
	memset(h.uid, 0, sizeof(h.uid));
	remappr_cluster_on_member(6, &h);

	zassert_equal(remappr_identity_nodes(n, ARRAY_SIZE(n)), 1U, "no UID: not listed");
	zassert_equal(n[0].uid[0], 0xA5);
	zassert_equal(n[0].personality, REMAPPR_PERSONALITY_MOUSE_NODE);
	zassert_equal(n[0].short_id, 5, "its relay address");
	zassert_equal(n[0].state, BIT(REMAPPR_WIRE_IDN_ONLINE) | BIT(REMAPPR_WIRE_IDN_SECURED) |
					  BIT(REMAPPR_WIRE_IDN_MEMBER));
	zassert_equal(remappr_identity_nodes(n, 0), 0U, "respects cap");

	remappr_cluster_on_member_left(5);
	zassert_equal(remappr_identity_nodes(n, ARRAY_SIZE(n)), 0U, "left: gone");
}
#endif

ZTEST(cluster, test_locked_build_id)
{
	Z_TEST_SKIP_IFNDEF(CONFIG_REMAPPR_CLUSTER_ID_LOCK);
	const struct remappr_cluster_id app = {.id = 9, .source = REMAPPR_CLUSTER_ID_APP};

	zassert_equal(info().id, 0x1234U);
	zassert_equal(info().id_source, REMAPPR_CLUSTER_ID_BUILD);
	zassert_true(info().flags & REMAPPR_CLUSTER_FLAG_LOCKED);
	zassert_equal(OPS->set_id(USR, 9), -EPERM);
	zassert_equal(OPS->split(USR, REMAPPR_CLUSTER_SELF), -EPERM);
	zassert_false(remappr_cluster_on_peer_id(&app, true), "a locked id never re-adopts");
	zassert_equal(info().id, 0x1234U);
}

ZTEST(cluster, test_membership_events)
{
	struct remappr_cluster_event ev;
	struct remappr_hello h;
	uint8_t pl[REMAPPR_CLUSTER_EVENT_MAX_LEN];

	fill_member(&h, 0xA5);
	remappr_cluster_on_member(5, &h);
	zassert_true(remappr_cluster_event_take(&ev));
	zassert_equal(ev.id, REMAPPR_CLUSTER_EVENT_MEMBER_JOINED);
	zassert_equal(ev.short_id, 5);

	const uint8_t golden[] = {0x05, 0x00, 8, 0xA5, 2, 3, 4, 5, 6, 7, 8};

	zassert_equal(remappr_cluster_event_payload(&ev, pl, sizeof(pl)), sizeof(golden));
	zassert_mem_equal(pl, golden, sizeof(golden));
	zassert_equal(remappr_cluster_event_payload(&ev, pl, 10), 0, "too small");

	remappr_cluster_on_member(5, &h); /* an update is no join */
	zassert_false(remappr_cluster_event_take(&ev));

	remappr_cluster_on_member_left(5);
	zassert_true(remappr_cluster_event_take(&ev));
	zassert_equal(ev.id, REMAPPR_CLUSTER_EVENT_MEMBER_LEFT);
	zassert_equal(ev.uid[0], 0xA5, "the leaver's UID");
	remappr_cluster_on_member_left(5); /* not a member any more */
	zassert_false(remappr_cluster_event_take(&ev));

	remappr_cluster_on_coordinator(0);
	remappr_cluster_on_coordinator(0); /* no change, no event */
	zassert_true(remappr_cluster_event_take(&ev));
	zassert_equal(ev.id, REMAPPR_CLUSTER_EVENT_COORDINATOR_CHANGED);
	zassert_equal(ev.uid_len, REMAPPR_NODE_UID_LEN, "this main's own UID");
	zassert_false(remappr_cluster_event_take(&ev));

	/* A full ring keeps the newest. */
	for (uint16_t i = 0; i < 6; i++) {
		remappr_cluster_on_coordinator((uint16_t)(10 + i));
	}
	zassert_true(remappr_cluster_event_take(&ev));
	zassert_equal(ev.short_id, 12, "the two oldest were dropped");
	while (remappr_cluster_event_take(&ev)) {
	}
	zassert_equal(ev.short_id, 15);
}

/* §5.5: CONFIG_REFUSED carries the refused identity and the reason in place of
 * a uid. */
ZTEST(cluster, test_config_refused_event)
{
	struct remappr_cluster_event ev;
	uint8_t pl[REMAPPR_CLUSTER_EVENT_MAX_LEN];

	while (remappr_cluster_event_take(&ev)) {
	}
	remappr_cluster_on_config_refused(0x96U, 0xA1B2C3D4U, REMAPPR_CLUSTER_REFUSE_SIZE);
	zassert_true(remappr_cluster_event_take(&ev));
	zassert_equal(ev.id, REMAPPR_CLUSTER_EVENT_CONFIG_REFUSED);

	const uint8_t tail[] = {9, 0x96, 0, 0, 0, 0xD4, 0xC3, 0xB2, 0xA1,
				REMAPPR_CLUSTER_REFUSE_SIZE};

	zassert_equal(remappr_cluster_event_payload(&ev, pl, sizeof(pl)), 12U);
	zassert_mem_equal(&pl[2], tail, sizeof(tail));
}

/* §5.9: a coordinator of another major blocks coordinated mode; unknown does not. */
ZTEST(cluster, test_coordinator_major)
{
	struct remappr_hello me = {0};

	remappr_cluster_hello_fill(&me);
	zassert_true(remappr_cluster_coordinator_major_ok(), "no parent yet");
	remappr_cluster_on_parent(true, me.fw_major);
	zassert_true(remappr_cluster_coordinator_major_ok());
	remappr_cluster_on_parent(true, (uint8_t)(me.fw_major + 1U));
	zassert_false(remappr_cluster_coordinator_major_ok());
	remappr_cluster_on_parent(false, 0U);
	zassert_true(remappr_cluster_coordinator_major_ok(), "a HELLO without the tail");
}

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER_LATENCY)
/* §11.1: a member's samples land in its own histogram, follow it when another
 * member leaves (the table compacts), and a clearing read zeroes them. */
ZTEST(cluster, test_latency_per_member)
{
	struct remappr_hello h;
	struct remappr_lat_hist out;
	uint8_t link = 0xFF;

	fill_member(&h, 0xA5);
	remappr_cluster_on_member(5, &h);
	fill_member(&h, 0xA6);
	remappr_cluster_on_member(6, &h);
	zassert_equal(remappr_cluster_member_count(), 2);

	remappr_cluster_latency_record(6, 300U);
	remappr_cluster_latency_record(6, 1500U);
	remappr_cluster_latency_record(5, 100U);
	remappr_cluster_latency_record(9, 100U); /* not a member: ignored */
	remappr_cluster_on_member_left(5);       /* 6 moves into 5's slot */

	zassert_ok(OPS->latency(USR, 6, true, &out, &link));
	zassert_equal(link, REMAPPR_CLUSTER_LINK_NODE_BUS);
	zassert_equal(out.n[remappr_lat_bucket(300U)], 1);
	zassert_equal(out.n[remappr_lat_bucket(1500U)], 1);
	zassert_equal(out.n[0], 0, "member 5's sample left with it");
	zassert_ok(OPS->latency(USR, 6, false, &out, &link));
	zassert_equal(out.n[remappr_lat_bucket(300U)], 0, "cleared by the first read");
	zassert_equal(OPS->latency(USR, 5, false, &out, &link), -EINVAL, "gone");
}
#endif

/* ---- §5.2 side resolution (D7) ------------------------------------------ */

static void peer_side(uint8_t side, uint8_t source, uint8_t flags, bool coordinator)
{
	const uint8_t tail[REMAPPR_NODE_HB_SIDE_LEN] = {side, source, flags};

	remappr_cluster_on_peer_side(0, tail, coordinator);
}

static uint8_t my_source(void)
{
	return info().my_side_source;
}

ZTEST(cluster, test_side_complement)
{
	uint8_t tail[REMAPPR_NODE_HB_SIDE_LEN];

	peer_side(REMAPPR_SIDE_LEFT, REMAPPR_SIDE_SRC_STRAP, 0, true);
	zassert_equal(info().my_side, REMAPPR_SIDE_NONE, "no side map: never infers");

	remappr_cluster_set_side_count(2);
	zassert_equal(info().my_side, REMAPPR_SIDE_RIGHT, "the strapped left's complement");
	zassert_equal(my_source(), REMAPPR_SIDE_SRC_INFERRED);
	zassert_equal(info().flags & REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT, 0);

	remappr_cluster_side_tail(tail);
	zassert_equal(tail[0], REMAPPR_SIDE_RIGHT);
	zassert_equal(tail[1], REMAPPR_SIDE_SRC_INFERRED);
	zassert_equal(tail[2], REMAPPR_SIDE_FLAG_COMPLEMENT, "so the peer never infers back");

	/* Once inferred the side stays (remembered), even with the peer gone. */
	remappr_cluster_on_peer_side(0, NULL, false);
	zassert_equal(info().my_side, REMAPPR_SIDE_RIGHT);

	/* SET_SIDE 0xFF forgets it; with no peer and no USB there is nothing to infer. */
	zassert_ok(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_NONE));
	zassert_equal(info().my_side, REMAPPR_SIDE_NONE);
	zassert_equal(my_source(), REMAPPR_SIDE_SRC_NONE);
}

ZTEST(cluster, test_side_no_complement_of_complement)
{
	remappr_cluster_set_side_count(2);
	peer_side(REMAPPR_SIDE_LEFT, REMAPPR_SIDE_SRC_INFERRED, REMAPPR_SIDE_FLAG_COMPLEMENT, true);
	zassert_equal(info().my_side, REMAPPR_SIDE_NONE);

	/* A garbage source is no claim at all. */
	peer_side(REMAPPR_SIDE_LEFT, 9, 0, true);
	zassert_equal(info().my_side, REMAPPR_SIDE_NONE);
}

ZTEST(cluster, test_side_conflict)
{
	uint8_t tail[REMAPPR_NODE_HB_SIDE_LEN];

	remappr_cluster_set_side_count(2);
	zassert_ok(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_LEFT));

	/* A strapped left outranks a stored one: this half runs the complement. */
	peer_side(REMAPPR_SIDE_LEFT, REMAPPR_SIDE_SRC_STRAP, 0, false);
	zassert_equal(info().my_side, REMAPPR_SIDE_RIGHT);
	zassert_equal(my_source(), REMAPPR_SIDE_SRC_STORED, "the claim is unchanged");
	zassert_true(info().flags & REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT);

	remappr_cluster_side_tail(tail);
	zassert_equal(tail[0], REMAPPR_SIDE_LEFT, "the tail carries the claimed side");
	zassert_equal(tail[1], REMAPPR_SIDE_SRC_STORED);
	zassert_equal(tail[2], REMAPPR_SIDE_FLAG_CONFLICT);

	/* A tie goes to the coordinator: this node is the main (sampled by the tail). */
	peer_side(REMAPPR_SIDE_LEFT, REMAPPR_SIDE_SRC_STORED, 0, false);
	zassert_equal(info().my_side, REMAPPR_SIDE_LEFT);
	zassert_equal(info().flags & REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT, 0);

	/* The peer leaving ends a conflict. */
	peer_side(REMAPPR_SIDE_LEFT, REMAPPR_SIDE_SRC_STRAP, 0, false);
	zassert_equal(info().my_side, REMAPPR_SIDE_RIGHT);
	remappr_cluster_on_peer_side(0, NULL, false);
	zassert_equal(info().my_side, REMAPPR_SIDE_LEFT);
	zassert_equal(info().flags & REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT, 0);
}

#if IS_ENABLED(CONFIG_REMAPPR_SIDE_PARTS)
#include <zephyr/device.h>
#include <remappr/part_registry.h>
#include <remappr/side_parts.h>

/* Two side-gated parts and one on both sides (§5.2, D7 part 4). */
static bool sp_ready(const struct device *dev)
{
	return device_is_ready(dev);
}
static const struct remappr_part_api sp_api = {.ready = sp_ready};
static const struct remappr_part_desc sp_desc = {.name = "SP", .cls = REMAPPR_SENSOR_CLASS_ANALOG};
static const struct device both_dev = {.name = "both"};
REMAPPR_PART_DEFINE(sp_a_both, .desc = &sp_desc, .dev = &both_dev, .api = &sp_api);
REMAPPR_PART_DEFINE(sp_b_left, .desc = &sp_desc, .dev = DEVICE_DT_GET(DT_NODELABEL(sp_left)),
		    .api = &sp_api);
REMAPPR_PART_DEFINE(sp_c_right, .desc = &sp_desc, .dev = DEVICE_DT_GET(DT_NODELABEL(sp_right)),
		    .api = &sp_api);

ZTEST(cluster, test_side_parts_once_per_boot)
{
	const struct device *l = DEVICE_DT_GET(DT_NODELABEL(sp_left));
	const struct device *r = DEVICE_DT_GET(DT_NODELABEL(sp_right));

	/* Another case may have set a side first: the first side of the boot wins
	 * either way, and a later side changes nothing. */
	zassert_ok(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_LEFT));
	zassert_ok(OPS->set_side(USR, REMAPPR_CLUSTER_SELF, REMAPPR_SIDE_RIGHT));
	zassert_true(device_is_ready(l) != device_is_ready(r), "exactly one side started");

	const struct device *on = device_is_ready(l) ? l : r;
	const struct device *off = device_is_ready(l) ? r : l;

	zassert_true(remappr_side_parts_absent(off));
	zassert_false(remappr_side_parts_absent(on));
	zassert_false(remappr_side_parts_absent(&both_dev));
	/* The other side's part has no index: the list is both + this side's. */
	zassert_equal(remappr_part_count(), 2);
	zassert_equal(remappr_part_at(0)->dev, &both_dev);
	zassert_equal(remappr_part_at(1)->dev, on);
	zassert_is_null(remappr_part_at(2));
	zassert_equal(remappr_part_index_of(off), -ENOENT);
	/* An encoder's index is this rank: below the count of the parts there are,
	 * which a node's devicetree count (node_counts.h) bounds. */
	zassert_equal(remappr_part_class_rank(off, REMAPPR_SENSOR_CLASS_ANALOG), -ENOENT);
	zassert_equal(remappr_part_class_rank(on, REMAPPR_SENSOR_CLASS_ANALOG), 1);
	zassert_equal(remappr_part_class_count(REMAPPR_SENSOR_CLASS_ANALOG), 2);
}
#endif
