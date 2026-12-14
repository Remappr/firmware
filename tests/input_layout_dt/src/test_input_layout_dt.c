/*
 * Input layout from the devicetree (docs/plans/input-layout-joystick-plan.md §2): the
 * native_sim overlay's remappr,input-layout node comes back as a table, with
 * defaults (pivot, position, shape) filled and disabled children dropped.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest assertions over the devicetree table glue, no abstraction

#include <remappr/input_layout_dt.h>
#include <zephyr/ztest.h>

ZTEST(input_layout_dt, test_node_becomes_the_table)
{
	struct remappr_input_table t = {0};

	zassert_true(remappr_input_layout_dt(&t), "node declared");
	zassert_equal(t.form, REMAPPR_INPUT_FORM_MOUSE);
	zassert_equal(t.key_count, 0, "keymap part untouched");
	zassert_equal(t.def_count, 5, "disabled child dropped");
}

ZTEST(input_layout_dt, test_child_fields_and_defaults)
{
	struct remappr_input_table t = {0};

	remappr_input_layout_dt(&t);

	const struct remappr_input_def *left = &t.defs[0];

	zassert_equal(left->cls, REMAPPR_INPUT_CLASS_BUTTON);
	zassert_equal(left->shape, REMAPPR_INPUT_SHAPE_MOUSE_LEFT);
	zassert_equal(left->position, 0);
	zassert_equal(left->w, 150);
	zassert_equal(left->h, 300);
	zassert_equal(left->rot, -500, "negative rotation survives");
	zassert_equal(left->rotx, 150, "explicit pivot");
	zassert_equal(left->roty, 300);

	const struct remappr_input_def *right = &t.defs[1];

	zassert_equal(right->x, 250);
	zassert_equal(right->rotx, 325, "default pivot = centre of rect");
	zassert_equal(right->roty, 150);

	const struct remappr_input_def *wheel = &t.defs[2];

	zassert_equal(wheel->cls, REMAPPR_INPUT_CLASS_WHEEL);
	zassert_equal(wheel->shape, REMAPPR_INPUT_SHAPE_AUTO, "shape defaults to 0");
	zassert_equal(wheel->position, REMAPPR_INPUT_POSITION_NONE,
		      "position defaults to none");
	zassert_equal(wheel->press_code, 0, "no press");

	const struct remappr_input_def *knob = &t.defs[3];

	zassert_equal(knob->cls, REMAPPR_INPUT_CLASS_ENCODER);
	zassert_equal(knob->press_code, 0x42, "press = the key node's input-code");

	const struct remappr_input_def *screen = &t.defs[4];

	zassert_equal(screen->cls, REMAPPR_INPUT_CLASS_DISPLAY);
	zassert_equal(screen->shape, REMAPPR_INPUT_SHAPE_SCREEN);
	zassert_equal(screen->w, 155);
}

ZTEST(input_layout_dt, test_table_pages_through_the_lib)
{
	struct remappr_input_table t = {0};
	struct remappr_input_entry e;

	remappr_input_layout_dt(&t);
	zassert_ok(remappr_input_table_ops.get(&t, 2, &e));
	zassert_equal(e.input_id, 0x0300, "first wheel");
	zassert_ok(remappr_input_table_ops.get(&t, 1, &e));
	zassert_equal(e.input_id, 0x0101, "second button");
}

ZTEST_SUITE(input_layout_dt, NULL, NULL, NULL, NULL, NULL);
