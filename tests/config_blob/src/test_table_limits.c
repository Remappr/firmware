/*
 * GET_TABLE_LIMITS / GET_OP_SUPPORT page encoders (lib/config_blob/table_limits.c).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/behavior.h>
#include <remappr/table_limits.h>
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
#include <remappr/autocorrect.h>
#endif

#define REC 9U /* length byte + 8 */

static struct remappr_behavior behaviors[1], cells[1], subs[1];
static struct remappr_combo combos[1];
static uint16_t positions[1];
static struct remappr_macro macros[1];
static struct remappr_macro_step steps[1];
static struct remappr_conditional conds[1];
static uint8_t cond_if[1], leader_usages[1];
static struct remappr_key_override overrides[1];
static struct remappr_leader_seq leaders[1];
static struct remappr_encoder encoders[1];
static struct remappr_slider_binding sliders[1];

static struct remappr_config_pools full_pools(void)
{
	return (struct remappr_config_pools){
		.behaviors = behaviors, .behaviors_cap = 128,
		.cells = cells, .cells_cap = 256,
		.combos = combos, .combos_cap = 64,   /* above the engine's COMBO_MAX */
		.combo_positions = positions, .combo_positions_cap = 128,
		.trigger_positions = positions, .trigger_positions_cap = 300,
		.subs = subs, .subs_cap = 64,
		.macros = macros, .macros_cap = 32,
		.macro_steps = steps, .macro_steps_cap = 256,
		.conditionals = conds, .conditionals_cap = 40, /* above the u32 mask */
		.conditional_if = cond_if, .conditional_if_cap = 64,
		.key_overrides = overrides, .key_overrides_cap = 32,
		.leaders = leaders, .leaders_cap = 16,
		.leader_usages = leader_usages, .leader_usages_cap = 80,
		.encoders = encoders, .encoders_cap = 4,
		.sliders = sliders, .sliders_cap = 2,
	};
}

struct rec {
	uint8_t table, res, unit, kind;
	uint32_t max;
};

/* Read every record, `cap` bytes of page at a time; asserts the framing. */
static size_t read_all(const struct remappr_config_pools *p, size_t cap,
		       struct rec *out, size_t out_max)
{
	uint8_t buf[256];
	size_t n = 0;
	uint16_t start = 0;

	zassert_true(cap <= sizeof(buf));
	for (;;) {
		int len = remappr_table_limits_page(p, start, buf, cap);

		zassert_true(len >= (int)REMAPPR_TLIM_HDR_LEN, "page %u: %d", start, len);
		zassert_equal(buf[0], 1U);
		const uint16_t total = sys_get_le16(&buf[1]);
		const uint16_t first = sys_get_le16(&buf[3]);
		const uint16_t count = sys_get_le16(&buf[5]);

		zassert_equal(first, start);
		zassert_equal((size_t)len, REMAPPR_TLIM_HDR_LEN + (size_t)count * REC);
		for (uint16_t i = 0; i < count; i++) {
			const uint8_t *r = &buf[REMAPPR_TLIM_HDR_LEN + i * REC];

			zassert_equal(r[0], 8U);
			zassert_true(n < out_max);
			out[n++] = (struct rec){r[1], r[2], r[3], r[4], sys_get_le32(&r[5])};
		}
		start += count;
		if (start >= total) {
			zassert_equal(start, total, "total consistent");
			zassert_equal(n, total);
			return n;
		}
		zassert_true(count > 0U, "forward progress");
	}
}

static const struct rec *find(const struct rec *r, size_t n, uint8_t table, uint8_t res)
{
	for (size_t i = 0; i < n; i++) {
		if (r[i].table == table && r[i].res == res) {
			return &r[i];
		}
	}
	return NULL;
}

static uint32_t want(const struct rec *r, size_t n, uint8_t table, uint8_t res)
{
	const struct rec *x = find(r, n, table, res);

	zassert_not_null(x, "table %u res %u listed", table, res);
	return x->max;
}

ZTEST(table_limits, test_every_table_reports_its_pool_and_the_usable_minimum)
{
	struct remappr_config_pools p = full_pools();
	struct rec r[64];
	size_t n = read_all(&p, 200, r, ARRAY_SIZE(r));

	zassert_equal(want(r, n, REMAPPR_TBL_BINDING, 0), 256U);
	zassert_equal(want(r, n, REMAPPR_TBL_BEHAVIOR, 0), 128U);
	zassert_equal(want(r, n, REMAPPR_TBL_COMBO, 0), REMAPPR_BEHAVIOR_COMBO_MAX,
		      "engine bound beats a bigger pool");
	zassert_equal(want(r, n, REMAPPR_TBL_COMBO, 1), 128U);
	zassert_equal(want(r, n, REMAPPR_TBL_COMBO, 2), REMAPPR_BEHAVIOR_COMBO_KEYS);
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 0), 32U);
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 1), 256U);
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 2), 256U);
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 3), REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH);
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 7), 2U);
	zassert_equal(want(r, n, REMAPPR_TBL_SUBS, 0), 64U);
	zassert_equal(want(r, n, REMAPPR_TBL_SUBS, 3), REMAPPR_BEHAVIOR_COMPOSITE_DEPTH);
	zassert_equal(want(r, n, REMAPPR_TBL_CONDITIONAL, 0), 32U, "u32 active mask");
	zassert_equal(want(r, n, REMAPPR_TBL_CONDITIONAL, 1), 64U);
	zassert_equal(want(r, n, REMAPPR_TBL_CONDITIONAL, 2), 64U);
	zassert_equal(want(r, n, REMAPPR_TBL_KEY_OVERRIDE, 0), 32U);
	zassert_equal(want(r, n, REMAPPR_TBL_LEADER, 0), 16U);
	zassert_equal(want(r, n, REMAPPR_TBL_LEADER, 1), 80U);
	zassert_equal(want(r, n, REMAPPR_TBL_LEADER, 2), REMAPPR_BEHAVIOR_LEADER_MAX);
	zassert_equal(want(r, n, REMAPPR_TBL_POSHOLD, 1), 300U);
	zassert_equal(want(r, n, REMAPPR_TBL_POSHOLD, 2), 255U, "u8 list length");
	zassert_equal(want(r, n, REMAPPR_TBL_ENCODER, 0), 4U);
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
	zassert_equal(want(r, n, REMAPPR_TBL_AUTOCORRECT, 2), REMAPPR_AUTOCORRECT_MAX_TYPO);
	zassert_equal(want(r, n, REMAPPR_TBL_AUTOCORRECT, 7), 1U);
#else
	zassert_is_null(find(r, n, REMAPPR_TBL_AUTOCORRECT, 2));
#endif
	zassert_equal(want(r, n, REMAPPR_TBL_SLIDER, 0), 2U);
	zassert_equal(want(r, n, REMAPPR_TLIM_TBL_GLOBAL, 6), REMAPPR_BEHAVIOR_LAYER_STACK);
	zassert_equal(want(r, n, REMAPPR_TLIM_TBL_DEF_DIR, 7), 1U);
	zassert_equal(want(r, n, REMAPPR_TLIM_TBL_DEF_DIR, 0), UINT16_MAX);
#if REMAPPR_BEHAVIOR_HAS_MACROS
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 4), REMAPPR_BEHAVIOR_DYNMACRO_SLOTS);
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 5), REMAPPR_BEHAVIOR_DYNMACRO_STEPS);
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS) && \
	(CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS > 0)
	zassert_equal(want(r, n, REMAPPR_TBL_ALT_REPEAT, 0),
		      CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS);
	zassert_equal(want(r, n, REMAPPR_TBL_ALT_REPEAT, 7), 1U);
#else
	zassert_is_null(find(r, n, REMAPPR_TBL_ALT_REPEAT, 0),
			"alt-repeat is advertised only when the build stores pairs");
#endif

	/* Stable order: (table, resource) ascending. */
	for (size_t i = 1; i < n; i++) {
		zassert_true(r[i - 1].table < r[i].table ||
			     (r[i - 1].table == r[i].table && r[i - 1].res < r[i].res),
			     "record %zu out of order", i);
	}
}

ZTEST(table_limits, test_a_small_page_budget_pages_the_same_listing)
{
	struct remappr_config_pools p = full_pools();
	struct rec all[64], paged[64];
	size_t n = read_all(&p, 200, all, ARRAY_SIZE(all));

	/* Room for exactly one record, then two. */
	zassert_equal(read_all(&p, REMAPPR_TLIM_HDR_LEN + REC, paged, ARRAY_SIZE(paged)), n);
	zassert_mem_equal(all, paged, n * sizeof(all[0]));
	zassert_equal(read_all(&p, REMAPPR_TLIM_HDR_LEN + 2U * REC, paged, ARRAY_SIZE(paged)), n);
	zassert_mem_equal(all, paged, n * sizeof(all[0]));
}

ZTEST(table_limits, test_a_page_without_room_for_one_record_is_refused)
{
	struct remappr_config_pools p = full_pools();
	uint8_t buf[64];

	zassert_equal(remappr_table_limits_page(&p, 0, buf, REMAPPR_TLIM_HDR_LEN + REC - 1U), -1);
	zassert_equal(remappr_table_limits_page(&p, 0, buf, REMAPPR_TLIM_HDR_LEN - 1U), -1);
	zassert_equal(remappr_table_limits_page(NULL, 0, buf, sizeof(buf)), -1);
}

ZTEST(table_limits, test_start_past_the_end_is_an_empty_page_with_the_total)
{
	struct remappr_config_pools p = full_pools();
	struct rec r[64];
	size_t n = read_all(&p, 200, r, ARRAY_SIZE(r));
	uint8_t buf[64];

	zassert_equal(remappr_table_limits_page(&p, (uint16_t)(n + 5), buf, sizeof(buf)),
		      (int)REMAPPR_TLIM_HDR_LEN);
	zassert_equal(sys_get_le16(&buf[1]), n);
	zassert_equal(sys_get_le16(&buf[3]), n + 5);
	zassert_equal(sys_get_le16(&buf[5]), 0U);
}

ZTEST(table_limits, test_a_family_built_out_lists_no_table_and_zero_is_a_real_limit)
{
	struct remappr_config_pools p = full_pools();
	struct rec r[64];

	p.combos = NULL;
	p.combos_cap = 0;
	p.macros = NULL;
	p.macros_cap = 0;
	p.encoders = NULL;
	p.encoders_cap = 0;
	p.leaders_cap = 0; /* decodable, but holds none */
	size_t n = read_all(&p, 200, r, ARRAY_SIZE(r));

	zassert_is_null(find(r, n, REMAPPR_TBL_COMBO, 0));
	zassert_is_null(find(r, n, REMAPPR_TBL_MACRO, 0));
	zassert_is_null(find(r, n, REMAPPR_TBL_ENCODER, 0));
	zassert_equal(want(r, n, REMAPPR_TBL_LEADER, 0), 0U);
}

static size_t ops_page(uint32_t kinds, uint16_t start, uint8_t *buf, size_t cap)
{
	int len = remappr_op_support_page(kinds, start, buf, cap);

	zassert_true(len >= (int)REMAPPR_TLIM_HDR_LEN);
	return (size_t)len;
}

ZTEST(table_limits, test_op_support_lists_every_peripheral_kind)
{
	uint8_t buf[200];
	const uint32_t kinds = BIT(REMAPPR_PERIPH_HAPTIC);
	size_t len = ops_page(kinds, 0, buf, sizeof(buf));

	zassert_equal(sys_get_le16(&buf[1]), REMAPPR_PERIPH_RAWHID + 1U);
	zassert_equal(sys_get_le16(&buf[5]), REMAPPR_PERIPH_RAWHID + 1U);
	zassert_equal(len, REMAPPR_TLIM_HDR_LEN + (REMAPPR_PERIPH_RAWHID + 1U) * REC);
	for (unsigned int k = 0; k <= REMAPPR_PERIPH_RAWHID; k++) {
		const uint8_t *r = &buf[REMAPPR_TLIM_HDR_LEN + k * REC];
		const bool ok = (k == REMAPPR_PERIPH_HAPTIC);

		zassert_equal(r[0], 8U);
		zassert_equal(r[1], REMAPPR_OP_DOMAIN_PERIPHERAL);
		zassert_equal(r[2], k);
		zassert_equal(r[3], ok ? REMAPPR_OP_FLAG_AVAILABLE : 0U);
		zassert_equal(r[4], ok ? 0U : REMAPPR_OP_MISSING_DRIVER);
		zassert_equal(sys_get_le16(&r[5]), 0U);
		zassert_equal(sys_get_le16(&r[7]), UINT16_MAX);
	}
}

ZTEST(table_limits, test_op_support_pages_and_refuses_a_page_without_room)
{
	uint8_t buf[64];
	size_t len = ops_page(0, 3, buf, REMAPPR_TLIM_HDR_LEN + 2U * REC);

	zassert_equal(len, REMAPPR_TLIM_HDR_LEN + 2U * REC);
	zassert_equal(sys_get_le16(&buf[3]), 3U);
	zassert_equal(sys_get_le16(&buf[5]), 2U);
	zassert_equal(buf[REMAPPR_TLIM_HDR_LEN + 2], 3U, "first record of the page is op 3");
	zassert_equal(remappr_op_support_page(0, 0, buf, REMAPPR_TLIM_HDR_LEN + REC - 1U), -1);
}

ZTEST(table_limits, test_a_check_only_pools_struct_lists_by_capacity)
{
	struct remappr_config_pools p = {.combos_cap = 8, .macros_cap = 4};
	struct rec r[64];
	size_t n = read_all(&p, 200, r, ARRAY_SIZE(r));

	zassert_equal(want(r, n, REMAPPR_TBL_COMBO, 0), 8U, "sized, not backed");
	zassert_equal(want(r, n, REMAPPR_TBL_MACRO, 0), 4U);
	zassert_is_null(find(r, n, REMAPPR_TBL_LEADER, 0));
}

ZTEST_SUITE(table_limits, NULL, NULL, NULL, NULL, NULL);
