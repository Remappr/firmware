/*
 * Remappr keyboard_node — physical layout + position mapping.
 *
 * Split from main.c (see kb_internal.h). Owns keymap[] (geometry + off-matrix
 * input codes), resolves the board's `placement` token stream into that geometry
 * at boot (layout_build, via the pure lib/keymap_parse), and maps a raw input
 * event code back to its engine position (code_to_position). The DT-derived
 * geometry macros live in kb_internal.h so every TU sizes its arrays alike.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID)

#include <zephyr/input/input.h>          /* INPUT_KEY_* for the bench keymap[] init */
#include <dt-bindings/remappr/layout.h>  /* REMAPPR_PLACE_* + REMAPPR_KB_POS_BASE */
#include <remappr/keymap_parse.h>        /* pure parser: layout tokens + geometry */

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* One off-matrix position entry: its INPUT_KEY_* code, placed right after the
 * matrix positions (matrix slots stay zero — their position is in the event
 * code itself, and geometry is filled by layout_build()). */
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) && \
	DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
#define KB_EXTRA_ENTRY(node, prop, idx) \
	[KB_NUM_MATRIX + idx] = { .input_code = DT_PROP_BY_IDX(node, prop, idx) },
#endif

struct keymap_entry keymap[KB_NUM_POSITIONS] = {
	/* Element 0 (and, by zero-init, every matrix slot) starts cleared;
	 * layout_build() fills geometry and matrix positions need no input_code. */
	{0},
#if DT_NODE_EXISTS(KB_KEYMAP_NODE) && \
	DT_NODE_HAS_PROP(KB_KEYMAP_NODE, extra_input_codes)
	/* Off-matrix inputs (e.g. the onboard USER button): keep their code so
	 * code_to_position() can find them. */
	DT_FOREACH_PROP_ELEM(KB_KEYMAP_NODE, extra_input_codes, KB_EXTRA_ENTRY)
#endif
#if defined(BENCH_INPUTS)
	/* Tier-0 HIL bench inputs (§44.3) appended after the DT positions; they
	 * keep their INPUT_KEY_* / synthetic codes and type their label via the
	 * no-DT-layers fallback (input_to_hid_code) in engine_setup. The two
	 * synthetic encoder codes are rebound to RGB brightness there. */
	[KB_DT_POSITIONS +0] = {INPUT_KEY_UP},
	[KB_DT_POSITIONS +1] = {INPUT_KEY_DOWN},
	[KB_DT_POSITIONS +2] = {INPUT_KEY_LEFT},
	[KB_DT_POSITIONS +3] = {INPUT_KEY_RIGHT},
	[KB_DT_POSITIONS +4] = {INPUT_KEY_ENTER},
	[KB_DT_POSITIONS +5] = {INPUT_KEY_SPACE},
	[KB_DT_POSITIONS +6] = {BENCH_ENC_CW_CODE},
	[KB_DT_POSITIONS +7] = {BENCH_ENC_CCW_CODE},
#endif
};

/* ---- Physical layout from `placement` (keymap-dsl §6) --------------------
 *
 * The placement phandle-array is a flat token stream: each KEY() leads with an
 * &at marker, optionally followed by &x/&y/&w/&h/&rot/&rotx/&roty overrides;
 * GAP is a bare &skip. Each token carries one cell (`val`) plus a `kind`
 * discriminator (REMAPPR_PLACE_*). layout_build() walks it into one geometry
 * record per key, indexed by position (position == the ordinal &at). */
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

/* Resolve the `placement` token stream into keymap[] geometry via the pure
 * parser (lib/keymap_parse), then copy each record into the keymap entries.
 * Runs once at boot, before any GET_KEY_LAYOUT request. */
void layout_build(void)
{
	static struct remappr_key_geom geoms[KB_NUM_POSITIONS];
	const struct remappr_layout_grid grid = {
		.columns = KB_COLUMNS,
#if DT_NODE_HAS_PROP(KB_KEYMAP_NODE, rows)
		.rows = kb_rows,
		.nrows = KB_NUM_ROWS,
#endif
	};

	remappr_layout_build(kb_place_tokens, ARRAY_SIZE(kb_place_tokens), &grid,
			     geoms, KB_NUM_POSITIONS);

	for (size_t k = 0; k < KB_NUM_POSITIONS; k++) {
		keymap[k].x = geoms[k].x;
		keymap[k].y = geoms[k].y;
		keymap[k].w = geoms[k].w;
		keymap[k].h = geoms[k].h;
		keymap[k].rotation = geoms[k].rotation;
		keymap[k].rotx = geoms[k].rotx;
		keymap[k].roty = geoms[k].roty;
	}
}

#else /* no keymap node (bench / headless): geometry stays zero */
void layout_build(void) { }
#endif /* DT_NODE_EXISTS(KB_KEYMAP_NODE) */

int code_to_position(uint16_t code)
{
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: a coordinator-injected absolute whole-cluster position
	 * (kb_node_bus.c resolved it from a follower's raw event and posted it into
	 * kb_msgq) maps straight through — the engine bounds-checks it against the
	 * loaded cluster keymap's num_positions. Its code space sits above the matrix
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
