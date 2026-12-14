/*
 * Input layout unit tests (docs/plans/input-layout-joystick-plan.md §2): the 20-byte
 * entry codec (byte-locked golden, mirrored in the app's protocol tests), the
 * GET_INPUT_LAYOUT pager and the table source that merges keymap positions
 * with declared inputs. Pure, native_sim-tested.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest assertions over a pure pager + table source, no abstraction

#include <errno.h>
#include <string.h>

#include <remappr/byte_order.h>
#include <remappr/input_layout.h>
#include <zephyr/ztest.h>

/* A mouse's left button, rotated -15°: the golden the app decodes too. */
static const struct remappr_input_entry lmb = {
	.cls = REMAPPR_INPUT_CLASS_BUTTON,
	.shape = REMAPPR_INPUT_SHAPE_MOUSE_LEFT,
	.input_id = 0x0100,
	.position = 0,
	.x = 0, .y = 0, .w = 150, .h = 300,
	.rot = -1500,
	.rotx = 75, .roty = 150,
};

static const uint8_t lmb_wire[REMAPPR_INPUT_LAYOUT_ENTRY_LEN] = {
	0x01, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x96, 0x00, 0x2C, 0x01, 0x24, 0xFA, 0x4B, 0x00, 0x96, 0x00,
};

ZTEST(input_layout, test_entry_matches_golden)
{
	uint8_t out[REMAPPR_INPUT_LAYOUT_ENTRY_LEN];

	remappr_input_layout_put_entry(out, &lmb);
	zassert_mem_equal(out, lmb_wire, sizeof(lmb_wire));
}

ZTEST(input_layout, test_input_id_packs_class_and_ordinal)
{
	zassert_equal(remappr_input_id(REMAPPR_INPUT_CLASS_WHEEL, 0), 0x0300);
	zassert_equal(remappr_input_id(REMAPPR_INPUT_CLASS_BUTTON, 7), 0x0107);
	zassert_equal(remappr_input_id(REMAPPR_INPUT_CLASS_KEY, 255), 0x00FF);
	zassert_equal(remappr_input_id(REMAPPR_INPUT_CLASS_KEY, 256),
		      REMAPPR_INPUT_ID_NONE);
}

/* ---- the table source --------------------------------------------------- */

/* Keymap geometry: key i sits at (i * 100, 0), 1u square. */
static int grid_geom(void *user, uint16_t pos, struct remappr_input_def *out)
{
	uint16_t n = *(const uint16_t *)user;

	if (pos >= n) {
		return -EINVAL;
	}
	out->x = (uint16_t)(pos * 100U);
	out->w = 100;
	out->h = 100;
	out->rotx = (uint16_t)(pos * 100U + 50U);
	out->roty = 50;
	return 0;
}

static const struct remappr_input_def mouse_defs[] = {
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .shape = REMAPPR_INPUT_SHAPE_MOUSE_LEFT,
	  .position = 0, .w = 150, .h = 300, .rot = -1500, .rotx = 75, .roty = 150 },
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .shape = REMAPPR_INPUT_SHAPE_MOUSE_RIGHT,
	  .position = 1, .x = 250, .w = 150, .h = 300 },
	{ .cls = REMAPPR_INPUT_CLASS_WHEEL, .shape = REMAPPR_INPUT_SHAPE_WHEEL,
	  .position = REMAPPR_INPUT_POSITION_NONE, .x = 175, .y = 50, .w = 50, .h = 100 },
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .position = 2, .x = 175, .y = 160,
	  .w = 50, .h = 50 },
};

static const struct remappr_input_table mouse_table = {
	.form = REMAPPR_INPUT_FORM_MOUSE,
	.defs = mouse_defs,
	.def_count = ARRAY_SIZE(mouse_defs),
};

ZTEST(input_layout, test_table_ordinals_count_per_class)
{
	struct remappr_input_entry e;
	void *user = (void *)&mouse_table;

	zassert_equal(remappr_input_table_ops.count(user), 4);
	zassert_equal(remappr_input_table_ops.form(user), REMAPPR_INPUT_FORM_MOUSE);

	zassert_ok(remappr_input_table_ops.get(user, 0, &e));
	zassert_equal(e.input_id, 0x0100);
	zassert_ok(remappr_input_table_ops.get(user, 2, &e));
	zassert_equal(e.input_id, 0x0300, "first wheel");
	zassert_equal(e.position, REMAPPR_INPUT_POSITION_NONE);
	zassert_ok(remappr_input_table_ops.get(user, 3, &e));
	zassert_equal(e.input_id, 0x0102, "third button, after the wheel");
	zassert_not_equal(remappr_input_table_ops.get(user, 4, &e), 0);
}

/* Two sliders declared in the other order than their parts rank: each takes
 * its part's rank as its ordinal; one without a part counts by order. */
static const char slider_a; /* stand-ins for the parts' devices */
static const char slider_b;

static int rank_of(const void *part)
{
	return (part == &slider_a) ? 0 : (part == &slider_b) ? 1 : -ENOENT;
}

static const struct remappr_input_def slider_defs[] = {
	{ .cls = REMAPPR_INPUT_CLASS_SLIDER, .position = REMAPPR_INPUT_POSITION_NONE,
	  .part = &slider_b },
	{ .cls = REMAPPR_INPUT_CLASS_SLIDER, .position = REMAPPR_INPUT_POSITION_NONE,
	  .part = &slider_a },
	{ .cls = REMAPPR_INPUT_CLASS_SLIDER, .position = REMAPPR_INPUT_POSITION_NONE },
};

ZTEST(input_layout, test_table_part_rank_is_the_ordinal)
{
	struct remappr_input_entry e;
	struct remappr_input_table t = {
		.defs = slider_defs,
		.def_count = ARRAY_SIZE(slider_defs),
		.part_ordinal = rank_of,
	};
	const uint16_t s = (uint16_t)REMAPPR_INPUT_CLASS_SLIDER << 8;

	zassert_ok(remappr_input_table_ops.get(&t, 0, &e));
	zassert_equal(e.input_id, s | 1U, "declared first, ranked second");
	zassert_ok(remappr_input_table_ops.get(&t, 1, &e));
	zassert_equal(e.input_id, s | 0U);
	zassert_ok(remappr_input_table_ops.get(&t, 2, &e));
	zassert_equal(e.input_id, s | 2U, "no part: declaration order");

	/* Without the hook every input counts in declaration order. */
	t.part_ordinal = NULL;
	zassert_ok(remappr_input_table_ops.get(&t, 0, &e));
	zassert_equal(e.input_id, s | 0U);
}

ZTEST(input_layout, test_table_keys_come_first)
{
	static uint16_t nkeys = 3;
	static const struct remappr_input_def extra[] = {
		{ .cls = REMAPPR_INPUT_CLASS_ENCODER, .shape = REMAPPR_INPUT_SHAPE_KNOB,
		  .position = REMAPPR_INPUT_POSITION_NONE, .x = 300, .w = 100, .h = 100 },
		{ .cls = REMAPPR_INPUT_CLASS_KEY, .position = 3, .x = 400, .w = 100,
		  .h = 100 },
	};
	const struct remappr_input_table t = {
		.key_count = 3,
		.key_geom = grid_geom,
		.key_user = &nkeys,
		.defs = extra,
		.def_count = ARRAY_SIZE(extra),
	};
	struct remappr_input_entry e;

	zassert_equal(remappr_input_table_ops.count((void *)&t), 5);
	zassert_ok(remappr_input_table_ops.get((void *)&t, 1, &e));
	zassert_equal(e.cls, REMAPPR_INPUT_CLASS_KEY);
	zassert_equal(e.shape, REMAPPR_INPUT_SHAPE_KEY);
	zassert_equal(e.position, 1);
	zassert_equal(e.input_id, 0x0001);
	zassert_equal(e.x, 100);
	zassert_equal(e.rotx, 150);

	zassert_ok(remappr_input_table_ops.get((void *)&t, 3, &e));
	zassert_equal(e.cls, REMAPPR_INPUT_CLASS_ENCODER);
	zassert_equal(e.input_id, 0x0200);

	zassert_ok(remappr_input_table_ops.get((void *)&t, 4, &e));
	zassert_equal(e.input_id, 0x0003, "declared key follows the keymap's");
}

/* Key 2 reports code 0x42; nothing else does. */
static int code_pos(void *user, uint16_t code)
{
	ARG_UNUSED(user);
	return (code == 0x42U) ? 2 : -1;
}

ZTEST(input_layout, test_table_press_takes_the_key_position)
{
	static uint16_t nkeys = 3;
	static const struct remappr_input_def defs[] = {
		{ .cls = REMAPPR_INPUT_CLASS_ENCODER, .position = 7,
		  .press_code = 0x42 },
		{ .cls = REMAPPR_INPUT_CLASS_ENCODER,
		  .position = REMAPPR_INPUT_POSITION_NONE, .press_code = 0x99 },
	};
	const struct remappr_input_table t = {
		.key_count = 3,
		.key_geom = grid_geom,
		.key_user = &nkeys,
		.code_position = code_pos,
		.defs = defs,
		.def_count = ARRAY_SIZE(defs),
	};
	struct remappr_input_entry e;

	zassert_ok(remappr_input_table_ops.get((void *)&t, 3, &e));
	zassert_equal(e.position, 2, "press overrides position");
	zassert_ok(remappr_input_table_ops.get((void *)&t, 4, &e));
	zassert_equal(e.position, REMAPPR_INPUT_POSITION_NONE,
		      "an unknown code keeps the declared position");
}

ZTEST(input_layout, test_table_without_key_geom_refuses_keys)
{
	const struct remappr_input_table t = { .key_count = 2 };
	struct remappr_input_entry e;

	zassert_not_equal(remappr_input_table_ops.get((void *)&t, 0, &e), 0);
}

/* ---- the pager ---------------------------------------------------------- */

ZTEST(input_layout, test_page_packs_header_and_entries)
{
	uint8_t buf[128];
	size_t len = 0;

	zassert_ok(remappr_input_layout_page(&remappr_input_table_ops,
					     (void *)&mouse_table, 0, buf,
					     sizeof(buf), &len));
	zassert_equal(len, REMAPPR_INPUT_LAYOUT_HDR_LEN +
			   4U * REMAPPR_INPUT_LAYOUT_ENTRY_LEN);

	static const uint8_t hdr[] = { 0x01, 0x03, 0x04, 0x00, 0x00, 0x00, 0x04 };

	zassert_mem_equal(buf, hdr, sizeof(hdr));
	zassert_mem_equal(&buf[REMAPPR_INPUT_LAYOUT_HDR_LEN], lmb_wire,
			  sizeof(lmb_wire));
}

ZTEST(input_layout, test_page_fits_two_per_bare_frame)
{
	uint8_t buf[47]; /* one bare frame: 7 + 2 x 20 */
	size_t len = 0;

	zassert_ok(remappr_input_layout_page(&remappr_input_table_ops,
					     (void *)&mouse_table, 1, buf,
					     sizeof(buf), &len));
	zassert_equal(len, sizeof(buf));
	zassert_equal(rd_u16(&buf[2]), 4, "total");
	zassert_equal(rd_u16(&buf[4]), 1, "start");
	zassert_equal(buf[6], 2, "count");
	zassert_equal(buf[REMAPPR_INPUT_LAYOUT_HDR_LEN + 1],
		      REMAPPR_INPUT_SHAPE_MOUSE_RIGHT);
}

ZTEST(input_layout, test_page_past_the_end_is_empty)
{
	uint8_t buf[64];
	size_t len = 0;

	zassert_ok(remappr_input_layout_page(&remappr_input_table_ops,
					     (void *)&mouse_table, 9, buf,
					     sizeof(buf), &len));
	zassert_equal(len, REMAPPR_INPUT_LAYOUT_HDR_LEN);
	zassert_equal(buf[6], 0);
}

ZTEST(input_layout, test_page_too_small_is_refused)
{
	uint8_t buf[26];
	size_t len = 0;

	zassert_equal(remappr_input_layout_page(&remappr_input_table_ops,
						(void *)&mouse_table, 0, buf, 6,
						&len), -ENOSPC);
	zassert_equal(remappr_input_layout_page(&remappr_input_table_ops,
						(void *)&mouse_table, 0, buf,
						sizeof(buf), &len), -ENOSPC);
}

/* A source whose count() over-reports: the pager reports it, not garbage. */
static uint16_t liar_count(void *user)
{
	ARG_UNUSED(user);
	return 2;
}

static int liar_get(void *user, uint16_t idx, struct remappr_input_entry *out)
{
	ARG_UNUSED(user);
	ARG_UNUSED(out);
	return (idx == 0U) ? 0 : -EINVAL;
}

ZTEST(input_layout, test_page_reports_a_lying_source)
{
	static const struct remappr_input_layout_ops liar = {
		.count = liar_count,
		.get = liar_get,
	};
	uint8_t buf[64];
	size_t len = 0;

	zassert_equal(remappr_input_layout_page(&liar, NULL, 0, buf, sizeof(buf),
						&len), -EIO);
	/* No form op: the form defaults to "from the personality". */
	zassert_ok(remappr_input_layout_page(&liar, NULL, 2, buf, sizeof(buf),
					     &len));
	zassert_equal(buf[1], REMAPPR_INPUT_FORM_PERSONALITY);
}

ZTEST_SUITE(input_layout, NULL, NULL, NULL, NULL, NULL);
