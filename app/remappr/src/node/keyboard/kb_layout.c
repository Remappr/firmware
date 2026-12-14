/*
 * Remappr keyboard_node — physical layout + position mapping.
 *
 * Split from main.c (see kb_internal.h). Owns keymap[] (the off-matrix input
 * codes, const) and the per-position geometry table, resolves the board's
 * `placement` token stream into that table at boot (layout_build, via the pure
 * lib/keymap_parse), and maps a raw input event code back to its engine position
 * (code_to_position). The DT-derived geometry macros live in kb_internal.h so
 * every TU sizes its arrays alike.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID)

#include <dt-bindings/remappr/layout.h>  /* REMAPPR_PLACE_* + REMAPPR_KB_POS_BASE */
#include <remappr/keymap_parse.h>        /* pure parser: layout tokens + geometry */

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* One off-matrix position entry: its INPUT_KEY_* code, placed right after the
 * matrix positions (matrix slots stay zero — their position is in the event
 * code itself). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) && \
	DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
#define KB_EXTRA_ENTRY(node, prop, idx) \
	[KB_NUM_MATRIX + idx] = { .input_code = DT_PROP_BY_IDX(node, prop, idx) },
#endif

const struct keymap_entry keymap[KB_NUM_POSITIONS] = {
	/* Element 0 (and, by zero-init, every matrix slot) starts cleared: a
	 * matrix position needs no input_code. */
	{0},
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) && \
	DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
	/* Off-matrix inputs (e.g. the onboard USER button): keep their code so
	 * code_to_position() can find them. */
	DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, extra_input_codes, KB_EXTRA_ENTRY)
#endif
	/* Extra-input nodes: off-matrix keys declared outside the keymap node,
	 * after the keymap's positions in instance order. */
#define KB_EXTRA_NODE_ENTRY(inst, _) \
	[KB_DT_POSITIONS + inst] = { \
		.input_code = DT_PROP(DT_INST(inst, remappr_extra_input), input_code) },
	LISTIFY(KB_NUM_EXTRA_NODES, KB_EXTRA_NODE_ENTRY, ())
};

/* ---- Physical layout from `placement` (keymap-dsl §6) --------------------
 *
 * The placement phandle-array is a flat token stream: each KEY() leads with an
 * &at marker, optionally followed by &x/&y/&w/&h/&rot/&rotx/&roty overrides;
 * GAP is a bare &skip. Each token carries one cell (`val`) plus a `kind`
 * discriminator (REMAPPR_PLACE_*). layout_build() walks it into one geometry
 * record per key, indexed by position (position == the ordinal &at), straight
 * into kb_geom[] — the one copy GET_KEY_LAYOUT reads. Zero until layout_build()
 * (and for good on a board with no keymap node). */
static struct remappr_key_geom kb_geom[KB_NUM_POSITIONS];

const struct remappr_key_geom *kb_key_geom(uint16_t position)
{
	return (position < KB_NUM_POSITIONS) ? &kb_geom[position] : NULL;
}

#if DT_NODE_EXISTS(KB_KEYMAP_NODE)

#define KB_PLACE_TOK(node, prop, idx) { \
	.kind = (uint8_t)DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), kind), \
	.val  = (uint16_t)DT_PHA_BY_IDX(node, prop, idx, val), \
},

static const struct remappr_place_tok kb_place_tokens[] = {
	DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, placement, KB_PLACE_TOK)
};

/* placement must carry exactly one KEY() per DT position: matrix (the `scan`
 * node's generated input-keymap) plus the off-matrix extra-input-codes. Catches
 * a placement / wiring / extra-codes mismatch. */
#define KB_PLACE_COUNT_AT(node, prop, idx) \
	+ (DT_PROP(DT_PHANDLE_BY_IDX(node, prop, idx), kind) == \
	   REMAPPR_PLACE_AT ? 1 : 0)
BUILD_ASSERT((0 DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, placement,
				     KB_PLACE_COUNT_AT)) == KB_DT_POSITIONS,
	     "remappr,keymap: placement KEY() count must equal matrix wiring + "
	     "extra-input-codes");

#define KB_COLUMNS DT_PROP(KB_KEYMAP_NODE, columns)
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, rows)
static const uint16_t kb_rows[] = DT_PROP(KB_KEYMAP_NODE, rows);
#define KB_NUM_ROWS ARRAY_SIZE(kb_rows)
#endif

/* Resolve the `placement` token stream into kb_geom[] via the pure parser
 * (lib/keymap_parse). Runs once at boot, before any GET_KEY_LAYOUT request. */
static void layout_build_keymap(void)
{
	const struct remappr_layout_grid grid = {
		.columns = KB_COLUMNS,
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, rows)
		.rows = kb_rows,
		.nrows = KB_NUM_ROWS,
#endif
	};

	remappr_layout_build(kb_place_tokens, ARRAY_SIZE(kb_place_tokens), &grid,
			     kb_geom, KB_NUM_POSITIONS);
}

#endif /* DT_NODE_EXISTS(KB_KEYMAP_NODE) */

/* Extra-input nodes with a `rect` (and `rot`) draw where the board says; the
 * rest stay zero here and remappr_layout_place_loose() lines them up under the
 * board. Rotation is stored 0..35999 like a placement key's. */
#define KB_EXTRA_NODE(inst) DT_INST(inst, remappr_extra_input)
#define KB_EXTRA_RECT(inst, i) DT_PROP_BY_IDX(KB_EXTRA_NODE(inst), rect, i)
#define KB_EXTRA_ROT(inst) \
	((uint16_t)((DT_PROP(KB_EXTRA_NODE(inst), rot) % 36000 + 36000) % 36000))
#define KB_EXTRA_GEOM(inst, _) \
	COND_CODE_1(DT_NODE_HAS_PROP(KB_EXTRA_NODE(inst), rect), \
		({ .x = KB_EXTRA_RECT(inst, 0), .y = KB_EXTRA_RECT(inst, 1), \
		   .w = KB_EXTRA_RECT(inst, 2), .h = KB_EXTRA_RECT(inst, 3), \
		   .rotation = KB_EXTRA_ROT(inst), \
		   .rotx = KB_EXTRA_RECT(inst, 0) + KB_EXTRA_RECT(inst, 2) / 2, \
		   .roty = KB_EXTRA_RECT(inst, 1) + KB_EXTRA_RECT(inst, 3) / 2 }), \
		({ 0 }))

#if KB_NUM_EXTRA_NODES > 0
#define KB_EXTRA_RECT_OK(inst, _) \
	&& (!DT_NODE_HAS_PROP(KB_EXTRA_NODE(inst), rect) || \
	    DT_PROP_LEN_OR(KB_EXTRA_NODE(inst), rect, 0) == 4)
BUILD_ASSERT(1 LISTIFY(KB_NUM_EXTRA_NODES, KB_EXTRA_RECT_OK, ()),
	     "remappr,extra-input: rect is <x y w h>");

static const struct remappr_key_geom kb_extra_geom[] = {
	LISTIFY(KB_NUM_EXTRA_NODES, KB_EXTRA_GEOM, (,))
};
#endif

void layout_build(void)
{
#if DT_NODE_EXISTS(KB_KEYMAP_NODE)
	layout_build_keymap();
#endif
#if KB_NUM_EXTRA_NODES > 0
	for (size_t i = 0; i < ARRAY_SIZE(kb_extra_geom); i++) {
		kb_geom[KB_DT_POSITIONS + i] = kb_extra_geom[i];
	}
#endif
	/* Anything still without a size (an extra input with no rect, a headless
	 * build's inert position) goes in a row under the board, never at 0,0 on
	 * top of a key. */
	remappr_layout_place_loose(kb_geom, KB_NUM_POSITIONS);
}

int code_to_position(uint16_t code)
{
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: a coordinator-injected absolute whole-cluster position
	 * (kb_node_bus.c resolved it from a follower's raw event and posted it into
	 * kb_msgq) maps straight through — the engine refuses a position past
	 * its KB_ENGINE_POSITIONS at post (the decoder refuses a cluster
	 * keymap wider than that), and one past the keymap's num_positions resolves
	 * to no cell. Its code space sits above the matrix
	 * range so a real matrix/off-matrix code can never alias a cluster position. */
	if (code >= REMAPPR_KB_CLUSTER_POS_BASE) {
		return (int)(code - REMAPPR_KB_CLUSTER_POS_BASE);
	}
#endif
	/* Matrix events carry their position in the code (REMAPPR_KB_POS_BASE +
	 * index, generated by the overlay `wiring`); map it back directly. */
	if (code >= REMAPPR_KB_POS_BASE) {
		uint16_t p = (uint16_t)(code - REMAPPR_KB_POS_BASE);

		return (p < KB_NUM_MATRIX) ? (int)p : -1;
	}
	/* Off-matrix inputs (onboard button, bench) keep an INPUT_KEY_* code and
	 * live after the matrix positions; find them by code. */
	for (size_t i = KB_NUM_MATRIX; i < KB_NUM_POSITIONS; i++) {
		if (keymap[i].input_code == code) {
			return (int)i;
		}
	}
	return -1;
}

#endif /* CONFIG_REMAPPR_HID */
