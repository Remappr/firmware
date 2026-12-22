/*
 * Action-binding decode suite (§F, Phase F): the optional, additive
 * TBL_ACTION_BINDING table decodes into a sparse {position, action} list. An
 * absent table yields zero bindings, action fields pass through verbatim (the
 * resolver judges an unknown kind), positions are validated against the table's
 * num_positions, and the codec rejects a bad version, a truncated frame, a
 * record count that overruns the frame or the caller's pool, and a position-less
 * non-empty table.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <remappr/function.h>
#include <remappr/action.h>
#include <zephyr/ztest.h>

#define NUM_POS 4U

/* Build a minimal valid blob; @p p, when non-NULL, appends an action table. */
static void build(struct bb *b, void (*p)(struct bb *))
{
	bb_init(b);
	if (p != NULL) {
		p(b);
	}
	bb_finalize(b, 1, 1, 1);
}

static void act_two(struct bb *b)
{
	bb_actions_begin(b, 2, NUM_POS);
	/* position 0 -> keyboard 'a' (0x04) with no extra mods */
	bb_action(b, 0, REMAPPR_ACT_KEYBOARD, 0x04, 0, 0);
	/* position 3 -> consumer Volume Up (0x00E9) */
	bb_action(b, 3, REMAPPR_ACT_CONSUMER, 0x00E9, 0, 0);
	bb_actions_end(b);
}

static void act_unknown_kind(struct bb *b)
{
	bb_actions_begin(b, 1, NUM_POS);
	bb_action(b, 1, 99 /* not a known kind */, 0x1234, 0x5678, 0x9ABC);
	bb_actions_end(b);
}

static void act_empty(struct bb *b)
{
	bb_actions_begin(b, 0, 0);
	bb_actions_end(b);
}

static void act_bad_version(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_ACTION_BINDING, 2); /* unsupported */
	bb_put16(b, 0);
	bb_put16(b, 0);
	bb_table_end(b);
}

static void act_short_header(struct bb *b)
{
	bb_table_begin(b, REMAPPR_TBL_ACTION_BINDING, 1);
	bb_put16(b, 0); /* only 2 bytes — header needs 4 */
	bb_table_end(b);
}

static void act_count_overruns_frame(struct bb *b)
{
	bb_actions_begin(b, 2, NUM_POS); /* claims 2 ... */
	bb_action(b, 0, REMAPPR_ACT_KEYBOARD, 0x04, 0, 0); /* ... writes 1 */
	bb_actions_end(b);
}

static void act_position_out_of_range(struct bb *b)
{
	bb_actions_begin(b, 1, NUM_POS);
	bb_action(b, NUM_POS, REMAPPR_ACT_KEYBOARD, 0x04, 0, 0); /* >= num_positions */
	bb_actions_end(b);
}

static void act_positionless_nonempty(struct bb *b)
{
	bb_actions_begin(b, 1, 0); /* count 1 but no position-space */
	bb_action(b, 0, REMAPPR_ACT_KEYBOARD, 0x04, 0, 0);
	bb_actions_end(b);
}

ZTEST(blob_action, test_decode_present)
{
	struct bb b;
	struct remappr_action_binding out[8];
	uint16_t count, num_positions;

	build(&b, act_two);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 8, &count,
						    &num_positions),
		      REMAPPR_CONFIG_OK);
	zassert_equal(count, 2);
	zassert_equal(num_positions, NUM_POS);

	zassert_equal(out[0].position, 0);
	zassert_equal(out[0].action.kind, REMAPPR_ACT_KEYBOARD);
	zassert_equal(out[0].action.code, 0x04);

	zassert_equal(out[1].position, 3);
	zassert_equal(out[1].action.kind, REMAPPR_ACT_CONSUMER);
	zassert_equal(out[1].action.code, 0x00E9);
}

ZTEST(blob_action, test_decode_round_trips_through_resolver)
{
	struct bb b;
	struct remappr_action_binding out[8];
	uint16_t count, num_positions;
	struct remappr_output_descriptor desc;

	build(&b, act_two);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 8, &count,
						    &num_positions),
		      REMAPPR_CONFIG_OK);

	/* The decoded action feeds the pure resolver unchanged. */
	const struct remappr_action_caps caps = {.functions = REMAPPR_FN_KBD};

	zassert_equal(remappr_action_resolve(REMAPPR_PERSONALITY_KEYBOARD_NODE, &caps,
					     &out[0].action, true, &desc),
		      REMAPPR_ACTION_OK);
	zassert_equal(desc.kind, REMAPPR_ACT_KEYBOARD);
	zassert_equal(desc.u.kbd.usage, 0x04);
}

ZTEST(blob_action, test_field_endianness_passthrough)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count, num_positions;

	build(&b, act_unknown_kind);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_OK);
	zassert_equal(count, 1);
	/* Unknown kind passes through verbatim (resolver judges it later). */
	zassert_equal(out[0].action.kind, 99);
	zassert_equal(out[0].action.code, 0x1234);
	zassert_equal(out[0].action.arg0, 0x5678);
	zassert_equal(out[0].action.arg1, 0x9ABC);
}

ZTEST(blob_action, test_table_optional)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count = 0xFFFF, num_positions = 0xFFFF;

	build(&b, NULL);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_OK);
	zassert_equal(count, 0);
	zassert_equal(num_positions, 0);
}

ZTEST(blob_action, test_empty_table_ok)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count, num_positions;

	build(&b, act_empty);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_OK);
	zassert_equal(count, 0);
}

ZTEST(blob_action, test_bad_version_rejected)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count, num_positions;

	build(&b, act_bad_version);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

ZTEST(blob_action, test_short_header_rejected)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count, num_positions;

	build(&b, act_short_header);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(blob_action, test_count_overruns_frame_rejected)
{
	struct bb b;
	struct remappr_action_binding out[8];
	uint16_t count, num_positions;

	build(&b, act_count_overruns_frame);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 8, &count,
						    &num_positions),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(blob_action, test_count_over_pool_cap_rejected)
{
	struct bb b;
	struct remappr_action_binding out[1];
	uint16_t count, num_positions;

	build(&b, act_two); /* 2 records ... */
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 1, &count,
						    &num_positions),
		      REMAPPR_CONFIG_ERR_BOUNDS); /* ... pool holds 1 */
}

ZTEST(blob_action, test_position_out_of_range_rejected)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count, num_positions;

	build(&b, act_position_out_of_range);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_ERR_REFERENCE);
}

ZTEST(blob_action, test_positionless_nonempty_rejected)
{
	struct bb b;
	struct remappr_action_binding out[2];
	uint16_t count, num_positions;

	build(&b, act_positionless_nonempty);
	zassert_equal(remappr_config_decode_actions(b.buf, b.len, out, 2, &count,
						    &num_positions),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST_SUITE(blob_action, NULL, NULL, NULL, NULL, NULL);
