/*
 * Leader-key suite (§43.5; external-firmware/external-firmware leader). A REMAPPR_BH_LEADER press opens
 * capture; the next keys' usages match against keymap->leaders[]. An exact match
 * fires the sequence output as a complete tap and closes leader; an invalid
 * prefix or a lapsed per-key window cancels it. Captured keys never type.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "test_common.h"
#include <zephyr/ztest.h>

#define U_G 0x0A
#define U_T 0x17

/* pos0 = leader; pos1 = G; pos2 = T; pos3 = B (plain, not in any sequence). */
static struct remappr_behavior cells[4];
static struct remappr_leader_seq leaders[2];
static struct remappr_keymap km;

/* Non-overlapping sequences: [G,T] => X, [T] => C. */
static const uint8_t seq_gt[] = {U_G, U_T};
static const uint8_t seq_t[]  = {U_T};

static void build(uint16_t window_ms)
{
	memset(cells, 0, sizeof(cells));
	cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_LEADER,
					     .tap = window_ms};
	cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_G};
	cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_T};
	cells[3] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_B};

	leaders[0] = (struct remappr_leader_seq){
		.usages = seq_gt, .num_usages = 2,
		.output = {.type = REMAPPR_BH_KEY, .tap = U_X}};
	leaders[1] = (struct remappr_leader_seq){
		.usages = seq_t, .num_usages = 1,
		.output = {.type = REMAPPR_BH_KEY, .tap = U_C}};

	km = (struct remappr_keymap){
		.cells = cells,
		.num_layers = 1,
		.num_positions = 4,
		.leaders = leaders,
		.num_leaders = 2,
		.default_tapping_term_ms = 200,
	};
	eng_start(&km);
}

/* press+release one position (a complete tap). */
static void tap(uint16_t pos, uint32_t t)
{
	press(pos, t);
	release(pos, t + MS(1));
}

/* ---- exact multi-key sequence fires the output --------------------------- */

ZTEST(leader, test_sequence_fires_output)
{
	build(0); /* window = default 200 ms */
	tap(0, MS(0));   /* leader */
	tap(1, MS(10));  /* G  (prefix of [G,T]) */
	tap(2, MS(20));  /* T  => [G,T] matches => X */

	zassert_true(cap_key_ever(U_X), "leader G T should emit X");
	zassert_false(cap_key_ever(U_G), "captured G must not type");
	zassert_false(cap_key_ever(U_T), "captured T must not type");
	zassert_equal(cap_last()[0], 0, "nothing left held");
}

/* ---- a single-key sequence fires as soon as it completes ----------------- */

ZTEST(leader, test_single_key_sequence)
{
	build(0);
	tap(0, MS(0));  /* leader */
	tap(2, MS(10)); /* T => [T] matches => C */

	zassert_true(cap_key_ever(U_C), "leader T should emit C");
	zassert_false(cap_key_ever(U_X), "multi-key sequence must not fire");
}

/* ---- an invalid first key cancels and types nothing ---------------------- */

ZTEST(leader, test_invalid_prefix_cancels)
{
	build(0);
	tap(0, MS(0));  /* leader */
	tap(3, MS(10)); /* B: no sequence starts with B => cancel */

	zassert_false(cap_key_ever(U_B), "captured B must not type");
	zassert_false(cap_key_ever(U_X), "no sequence fired");
	zassert_false(cap_key_ever(U_C), "no sequence fired");

	/* Leader is closed: a later B types normally. */
	tap(3, MS(100));
	zassert_true(cap_key_ever(U_B), "B types after leader closed");
}

/* ---- the per-key window lapsing cancels mid-sequence --------------------- */

ZTEST(leader, test_timeout_cancels)
{
	build(50); /* 50 ms per-key window */
	tap(0, MS(0));   /* leader */
	tap(1, MS(10));  /* G: a prefix of [G,T], waits for T */
	tick(MS(100));   /* window lapsed before T => cancel */
	tap(2, MS(110)); /* T now types normally (leader closed) -> emits [T]? no:
			  * leader is closed, so this is a plain T keypress. */

	zassert_false(cap_key_ever(U_X), "timed-out sequence must not fire");
	zassert_true(cap_key_ever(U_T), "T types after the leader timed out");
}

ZTEST_SUITE(leader, NULL, NULL, NULL, NULL, NULL);
