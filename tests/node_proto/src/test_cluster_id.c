// pattern-check: skip — ztest fixtures for the pure cluster-id rules.
/*
 * §5.1 cluster id: adopt precedence, the build lock, boot resolution, and the
 * §9.4 UID hash (lib/node_proto/cluster_id.c, subsys/remappr/node_uid/include/remappr/node_uid.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/cluster_id.h>
#include <remappr/node_uid.h>

ZTEST_SUITE(cluster_id, NULL, NULL, NULL, NULL, NULL);

#define ID(v, s) ((struct remappr_cluster_id){.id = (v), .source = (s)})

static bool adopt(struct remappr_cluster_id mine, struct remappr_cluster_id peer,
		  bool coord, bool locked)
{
	return remappr_cluster_id_should_adopt(&mine, &peer, coord, locked);
}

ZTEST(cluster_id, test_precedence)
{
	/* No id takes any id. */
	zassert_true(adopt(ID(0, 0), ID(5, REMAPPR_CLUSTER_ID_MINTED), false, false));
	/* Higher source wins whoever is coordinator. */
	zassert_true(adopt(ID(1, REMAPPR_CLUSTER_ID_MINTED),
			   ID(2, REMAPPR_CLUSTER_ID_BUILD), false, false));
	zassert_true(adopt(ID(1, REMAPPR_CLUSTER_ID_BUILD),
			   ID(2, REMAPPR_CLUSTER_ID_APP), false, false));
	zassert_false(adopt(ID(1, REMAPPR_CLUSTER_ID_BUILD),
			    ID(2, REMAPPR_CLUSTER_ID_MINTED), true, false));
	/* Equal source: the coordinator's id wins, a member's does not. */
	zassert_true(adopt(ID(1, REMAPPR_CLUSTER_ID_MINTED),
			   ID(2, REMAPPR_CLUSTER_ID_MINTED), true, false));
	zassert_false(adopt(ID(1, REMAPPR_CLUSTER_ID_MINTED),
			    ID(2, REMAPPR_CLUSTER_ID_MINTED), false, false));
	zassert_true(adopt(ID(1, REMAPPR_CLUSTER_ID_BUILD),
			   ID(2, REMAPPR_CLUSTER_ID_BUILD), true, false));
}

ZTEST(cluster_id, test_never_adopts)
{
	/* An empty or the same id. */
	zassert_false(adopt(ID(1, REMAPPR_CLUSTER_ID_MINTED), ID(0, 0), true, false));
	zassert_false(adopt(ID(1, REMAPPR_CLUSTER_ID_MINTED),
			    ID(1, REMAPPR_CLUSTER_ID_APP), true, false));
	/* An app id never re-adopts by itself, even from a coordinator's app id. */
	zassert_false(adopt(ID(1, REMAPPR_CLUSTER_ID_APP),
			    ID(2, REMAPPR_CLUSTER_ID_APP), true, false));
	/* A locked build id neither; unlocked it does. */
	zassert_false(adopt(ID(1, REMAPPR_CLUSTER_ID_BUILD),
			    ID(2, REMAPPR_CLUSTER_ID_APP), true, true));
	zassert_true(adopt(ID(1, REMAPPR_CLUSTER_ID_BUILD),
			   ID(2, REMAPPR_CLUSTER_ID_APP), true, false));
	/* The lock covers only a build id. */
	zassert_true(adopt(ID(1, REMAPPR_CLUSTER_ID_MINTED),
			   ID(2, REMAPPR_CLUSTER_ID_MINTED), true, true));
}

ZTEST(cluster_id, test_boot)
{
	struct remappr_cluster_id s;
	struct remappr_cluster_id r;

	s = ID(0, 0);
	r = remappr_cluster_id_boot(&s, 0);
	zassert_equal(r.id, 0U);
	zassert_equal(r.source, REMAPPR_CLUSTER_ID_NONE);

	s = ID(7, REMAPPR_CLUSTER_ID_MINTED);
	r = remappr_cluster_id_boot(&s, 0);
	zassert_equal(r.id, 7U);
	zassert_equal(r.source, REMAPPR_CLUSTER_ID_MINTED);

	/* A build id beats a stored minted or build id (a reflash takes it)... */
	r = remappr_cluster_id_boot(&s, 9);
	zassert_equal(r.id, 9U);
	zassert_equal(r.source, REMAPPR_CLUSTER_ID_BUILD);
	s = ID(8, REMAPPR_CLUSTER_ID_BUILD);
	r = remappr_cluster_id_boot(&s, 9);
	zassert_equal(r.id, 9U);

	/* ...but not an app id. */
	s = ID(3, REMAPPR_CLUSTER_ID_APP);
	r = remappr_cluster_id_boot(&s, 9);
	zassert_equal(r.id, 3U);
	zassert_equal(r.source, REMAPPR_CLUSTER_ID_APP);

	/* A stored id of 0 is no id, whatever its source byte says. */
	s = ID(0, REMAPPR_CLUSTER_ID_APP);
	r = remappr_cluster_id_boot(&s, 0);
	zassert_equal(r.source, REMAPPR_CLUSTER_ID_NONE);
}

ZTEST(cluster_id, test_uid_hash)
{
	/* FNV-1a 64 reference values. */
	zassert_equal(remappr_uid_hash(NULL, 0), 0xcbf29ce484222325ULL);
	zassert_equal(remappr_uid_hash((const uint8_t *)"a", 1), 0xaf63dc4c8601ec8cULL);

	/* Every byte counts: a 12-byte STM32 id differing in its last byte. */
	const uint8_t a[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
	const uint8_t b[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13};

	zassert_not_equal(remappr_uid_hash(a, sizeof(a)), remappr_uid_hash(b, sizeof(b)));
	zassert_not_equal(remappr_uid_hash(a, 8), remappr_uid_hash(a, sizeof(a)));
}

ZTEST(cluster_id, test_hysteresis)
{
	struct remappr_cluster_hyst h = {0};

	/* Up must hold 200 ms before the output follows. */
	zassert_false(remappr_cluster_hyst_step(&h, true, 1000, 200));
	zassert_false(remappr_cluster_hyst_step(&h, true, 1199, 200));
	zassert_true(remappr_cluster_hyst_step(&h, true, 1200, 200));

	/* A flap shorter than the hold never shows. */
	zassert_true(remappr_cluster_hyst_step(&h, false, 1300, 200));
	zassert_true(remappr_cluster_hyst_step(&h, false, 1450, 200));
	zassert_true(remappr_cluster_hyst_step(&h, true, 1460, 200), "back up: no switch");
	zassert_true(remappr_cluster_hyst_step(&h, false, 1470, 200), "the timer restarts");
	zassert_true(remappr_cluster_hyst_step(&h, false, 1669, 200));
	zassert_false(remappr_cluster_hyst_step(&h, false, 1670, 200), "down for 200 ms");

	/* Hold 0 follows at once. */
	zassert_true(remappr_cluster_hyst_step(&h, true, 2000, 0));
}

#define CLAIM(s, src, f, c) \
	((struct remappr_side_claim){.side = (s), .source = (src), .flags = (f), .coordinator = (c)})
#define L REMAPPR_SIDE_LEFT
#define R REMAPPR_SIDE_RIGHT
#define NONE REMAPPR_SIDE_NONE
#define USB REMAPPR_SIDE_FLAG_USB
#define CPL REMAPPR_SIDE_FLAG_COMPLEMENT

static uint8_t eff(struct remappr_side_claim own, struct remappr_side_claim peer, uint8_t n)
{
	return remappr_side_effective(&own, &peer, n);
}

ZTEST(cluster_id, test_side_complement)
{
	const struct remappr_side_claim strap_l = CLAIM(L, REMAPPR_SIDE_SRC_STRAP, 0, false);
	const struct remappr_side_claim usb_r = CLAIM(R, REMAPPR_SIDE_SRC_INFERRED, USB, true);
	const struct remappr_side_claim cpl_l = CLAIM(L, REMAPPR_SIDE_SRC_INFERRED, CPL, false);
	const struct remappr_side_claim none = CLAIM(NONE, REMAPPR_SIDE_SRC_NONE, 0, false);

	zassert_equal(remappr_side_complement(&strap_l, 2), R);
	zassert_equal(remappr_side_complement(&usb_r, 2), L, "a USB-inferred side counts");
	zassert_equal(remappr_side_complement(&cpl_l, 2), NONE, "never a complement's");
	zassert_equal(remappr_side_complement(&none, 2), NONE);
	zassert_equal(remappr_side_complement(&strap_l, 3), NONE, "two sides only");
	zassert_equal(remappr_side_complement(&strap_l, 0), NONE, "no side map");
}

ZTEST(cluster_id, test_side_conflict)
{
	const uint8_t st = REMAPPR_SIDE_SRC_STRAP, sd = REMAPPR_SIDE_SRC_STORED,
		      in = REMAPPR_SIDE_SRC_INFERRED;

	/* Different sides, or a side against none: no conflict. */
	zassert_equal(eff(CLAIM(L, in, 0, false), CLAIM(R, st, 0, true), 2), L);
	zassert_equal(eff(CLAIM(L, in, 0, false), CLAIM(NONE, 0, 0, true), 2), L);
	zassert_equal(eff(CLAIM(NONE, 0, 0, false), CLAIM(L, st, 0, true), 2), NONE);

	/* Higher source keeps it, whoever has USB or the cluster. */
	zassert_equal(eff(CLAIM(L, st, 0, false), CLAIM(L, sd, USB, true), 2), L);
	zassert_equal(eff(CLAIM(L, sd, USB, true), CLAIM(L, st, 0, false), 2), R);

	/* A tie: the USB half keeps it, then the coordinator. */
	zassert_equal(eff(CLAIM(L, st, USB, false), CLAIM(L, st, 0, true), 2), L);
	zassert_equal(eff(CLAIM(L, st, 0, true), CLAIM(L, st, USB, false), 2), R);
	zassert_equal(eff(CLAIM(R, sd, 0, true), CLAIM(R, sd, 0, false), 2), R);
	zassert_equal(eff(CLAIM(R, sd, 0, false), CLAIM(R, sd, 0, true), 2), L);

	/* Both halves decide alone and agree: exactly one moves. */
	const struct remappr_side_claim a = CLAIM(L, in, USB, false);
	const struct remappr_side_claim b = CLAIM(L, in, USB, true);

	zassert_equal(eff(a, b, 2), R);
	zassert_equal(eff(b, a, 2), L);

	/* No rule picks: both keep. */
	zassert_equal(eff(CLAIM(L, sd, 0, false), CLAIM(L, sd, 0, false), 2), L);

	/* The loser on a map of other than two sides has no complement. */
	zassert_equal(eff(CLAIM(L, sd, 0, false), CLAIM(L, sd, 0, true), 3), NONE);
}
