/*
 * Input layout from the devicetree (docs/plans/input-layout-joystick-plan.md §2): the
 * board's `remappr,input-layout` node, one child per input, turned into a const
 * remappr_input_def table at compile time. The pure table source and pager are
 * in lib/input_layout.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip devicetree-to-const-table glue plus one accessor, no abstraction

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <dt-bindings/remappr/input_layout.h>
#include <remappr/input_layout_dt.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif

/* The devicetree constants are the wire enums. */
BUILD_ASSERT(INPUT_CLASS_DISPLAY == REMAPPR_INPUT_CLASS_DISPLAY &&
	     INPUT_SHAPE_SCREEN == REMAPPR_INPUT_SHAPE_SCREEN &&
	     INPUT_FORM_FLIGHTSTICK == REMAPPR_INPUT_FORM_FLIGHTSTICK &&
	     INPUT_POSITION_NONE == REMAPPR_INPUT_POSITION_NONE,
	     "dt-bindings/remappr/input_layout.h drifted from the wire enums");

#define IL_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_input_layout)

#if DT_NODE_EXISTS(IL_NODE)
#if DT_CHILD_NUM_STATUS_OKAY(IL_NODE) > 0

#define IL_RECT(n, i) DT_PROP_BY_IDX(n, rect, i)

/* Pivot coordinate @p i (0 = x, 1 = y), or the centre of rect along it (@p o is
 * the origin index, @p s the size index) when the node gives none. Indices are
 * literals: DT_PROP_BY_IDX pastes them. */
#define IL_PIVOT(n, i, o, s)                                                   \
	COND_CODE_1(DT_NODE_HAS_PROP(n, pivot), (DT_PROP_BY_IDX(n, pivot, i)), \
		    (IL_RECT(n, o) + IL_RECT(n, s) / 2))

/* Input code of the key node `press` points at: a remappr,extra-input's
 * input-code, or an input driver child's zephyr,code; 0 without `press`. */
#define IL_PRESS_CODE(n)                                                       \
	COND_CODE_1(DT_NODE_HAS_PROP(n, press),                                \
		    (DT_PROP_OR(DT_PHANDLE(n, press), input_code,              \
				DT_PROP_OR(DT_PHANDLE(n, press), zephyr_code, 0))), \
		    (0))

/* The device `part` points at (the input's part), or NULL. */
#define IL_PART(n)                                                             \
	COND_CODE_1(DT_NODE_HAS_PROP(n, part),                                 \
		    ((const void *)DEVICE_DT_GET(DT_PHANDLE(n, part))), (NULL))

#define IL_DEF(n)                                                              \
	{                                                                      \
		.cls = (uint8_t)DT_PROP(n, class),                             \
		.shape = (uint8_t)DT_PROP(n, shape),                           \
		.position = (uint16_t)DT_PROP(n, position),                    \
		.x = (uint16_t)IL_RECT(n, 0),                                  \
		.y = (uint16_t)IL_RECT(n, 1),                                  \
		.w = (uint16_t)IL_RECT(n, 2),                                  \
		.h = (uint16_t)IL_RECT(n, 3),                                  \
		.rot = (int16_t)(uint16_t)DT_PROP(n, rot),                     \
		.rotx = (uint16_t)IL_PIVOT(n, 0, 0, 2),                        \
		.roty = (uint16_t)IL_PIVOT(n, 1, 1, 3),                        \
		.press_code = (uint16_t)IL_PRESS_CODE(n),                      \
		.part = IL_PART(n),                                            \
	},

#define IL_RECT_LEN_OK(n) && (DT_PROP_LEN(n, rect) == 4)
BUILD_ASSERT(1 DT_FOREACH_CHILD_STATUS_OKAY(IL_NODE, IL_RECT_LEN_OK),
	     "remappr,input-layout: every rect is <x y w h>");

static const struct remappr_input_def il_defs[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(IL_NODE, IL_DEF)
};

#define IL_DEFS      il_defs
#define IL_DEF_COUNT ARRAY_SIZE(il_defs)

#endif /* children */
#endif /* node */

#ifndef IL_DEFS
#define IL_DEFS      NULL
#define IL_DEF_COUNT 0U
#endif

#if defined(CONFIG_REMAPPR_PART)
/* @p part's rank among the parts of its own class. */
static int il_part_ordinal(const void *part)
{
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const struct remappr_part *p = remappr_part_at(i);

		if (p->dev == part) {
			return remappr_part_class_rank(part, p->desc->cls);
		}
	}
	return -ENOENT;
}
#define IL_PART_ORDINAL il_part_ordinal
#else
#define IL_PART_ORDINAL NULL
#endif

bool remappr_input_layout_dt(struct remappr_input_table *t)
{
	if (!DT_NODE_EXISTS(IL_NODE)) {
		return false;
	}
	t->form = (uint8_t)DT_PROP_OR(IL_NODE, form, REMAPPR_INPUT_FORM_PERSONALITY);
	t->defs = IL_DEFS;
	t->def_count = (uint16_t)IL_DEF_COUNT;
	t->part_ordinal = IL_PART_ORDINAL;
	return true;
}
