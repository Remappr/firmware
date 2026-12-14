/*
 * Remappr keymap-DSL parser (keymap-dsl §5/§6) — pure C, native_sim-testable.
 *
 * The keyboard_node app generates flat token / definition arrays from its
 * `remappr,keymap` devicetree node (the DT_FOREACH_* macros stay in the app);
 * this library turns those arrays into engine-ready geometry and behavior
 * cells. Splitting the algorithm from the devicetree lets the cursor walk,
 * action mapping and composite layout be unit-tested without a board.
 *
 * One vocabulary across JSON / devicetree / blob / engine (keymap-dsl §0.5):
 * the token `kind`s are REMAPPR_PLACE_* (dt-bindings/remappr/layout.h) and the
 * action `type`s are RBH_* == enum remappr_behavior_type.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_KEYMAP_PARSE_H_
#define REMAPPR_KEYMAP_PARSE_H_

#include <stddef.h>
#include <stdint.h>
#include <remappr/behavior_table.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Physical layout (§6) ------------------------------------------------ */

/* One element of the `placement` token stream: a REMAPPR_PLACE_* kind plus its
 * single cell value (whole key-units / whole degrees, as authored). */
struct remappr_place_tok {
	uint8_t  kind; /* REMAPPR_PLACE_* (dt-bindings/remappr/layout.h) */
	uint16_t val;
};

/* Resolved per-key geometry, 1/100 key-unit (rotation in 1/100 degree). */
struct remappr_key_geom {
	uint16_t x;        /* keycap top-left X           */
	uint16_t y;        /* keycap top-left Y           */
	uint16_t w;        /* width  (default 1.0u = 100) */
	uint16_t h;        /* height (default 1.0u = 100) */
	uint16_t rotation; /* 1/100 degree, clockwise     */
	uint16_t rotx;     /* rotation pivot X            */
	uint16_t roty;     /* rotation pivot Y            */
};

/* Grid config from the keymap node: the flat `columns` wrap, plus optional
 * per-row `rows` widths (when rows != NULL, rows[r] overrides columns for any
 * row r < nrows). */
struct remappr_layout_grid {
	uint16_t        columns;
	const uint16_t *rows;
	size_t          nrows;
};

/* Walk @p toks (ntoks elements) into @p out[0 .. npos) geometry per §6: each
 * KEY() (&at) auto-places at the running grid cursor and advances it (wrapping
 * per the grid); &x/&y reseed the cursor for explicit placement; &w/&h/&rot
 * override size and rotation; pivots default to the key centre. Writes at most
 * npos keys (extra &at markers are ignored — the app build-asserts the counts
 * match). out is fully written for every position in range. */
void remappr_layout_build(const struct remappr_place_tok *toks, size_t ntoks,
			  const struct remappr_layout_grid *grid,
			  struct remappr_key_geom *out, size_t npos);

/* Give every key that has no geometry (w == 0: an off-matrix input declared
 * without a rect) a 1.0u slot in one row a quarter unit under the placed keys'
 * bounding box, left to right in position order, so none is drawn on top of
 * another at 0,0. Placed keys (w != 0) are left as they are. */
void remappr_layout_place_loose(struct remappr_key_geom *g, size_t npos);

/* ---- Actions (§5.2) ------------------------------------------------------ */

/* One parsed action token: behavior type (RBH_* == REMAPPR_BH_*) plus up to two
 * raw params, optional tap-hold tuning (§5.6; 0 => keymap default), and the
 * DT_DEP_ORD that links a composite reference to its built pool entry (unused
 * for simple actions). One per keymap cell in the app's const (flash) layer
 * tables, so the fields are ordered widest-first (28 bytes on 32-bit, not 32);
 * initialize by designator only. */
// pattern-check: skip reordering a POD token struct's fields to drop padding
struct remappr_act_tok {
	uint32_t ref_ord;
	/* Positional-hold (§5.6/§28): when non-NULL, only these interrupting engine
	 * positions count toward a hold. Borrowed pointer (caller-owned storage). */
	const uint16_t *trigger_positions;
	uint16_t p0;
	uint16_t p1;
	uint16_t term_ms;
	uint16_t quick_tap_ms;
	uint16_t prior_idle_ms;
	/* &light COLOR/SET payload (§5.2-G); 0 for every non-lighting action. The
	 * engine reads these back as the lighting event's hue/sat/val. */
	uint16_t hue;
	uint8_t  type;
	uint8_t  flavor;
	uint8_t  num_trigger_positions;
	uint8_t  sat;
	uint8_t  val;
};

/* Map one action token to an engine cell per the §5.2 field semantics. A
 * composite type (TAP_DANCE / MOD_MORPH / MACRO) still needs its pool link
 * patched in by remappr_fill_composite() afterwards. */
struct remappr_behavior remappr_map_action(const struct remappr_act_tok *t);

/* Map one printable-ASCII char to its HID usage; *shift is set when Shift is
 * needed for that glyph. Returns 0 for an unmappable char (keymap-dsl §5.2-D
 * &type). */
uint8_t remappr_char_to_usage(char c, bool *shift);

/* Expand a literal string (&type) into macro steps: a TAP per glyph, batching a
 * Shift PRESS / RELEASE around shifted runs. Writes at most @p cap steps and
 * returns the count (unmappable chars are skipped). */
size_t remappr_string_to_steps(const char *s, struct remappr_macro_step *out,
			       size_t cap);

/* ---- Composites (§5.5) --------------------------------------------------- */

/* A composite gathered from one &multitap_ / &modswap_ / &macro_ node. */
struct remappr_comp_def {
	uint32_t                      ord;      /* DT_DEP_ORD, the link key       */
	uint8_t                       type;     /* RBH_TAP_DANCE/MOD_MORPH/MACRO  */
	uint16_t                      mods;     /* MOD_MORPH trigger (usage/mask) */
	const struct remappr_act_tok *subs;     /* dance steps / [normal,swapped] */
	uint8_t                       nsubs;
	const uint16_t               *musages;  /* MACRO: usage / delay-ms per step */
	uint8_t                       nmusages;
	const uint8_t                *mops;      /* MACRO: enum remappr_macro_op per
						 * step; NULL => every step is a TAP */
	const char                   *text;     /* &type (§5.2-D): literal expanded to
						 * TAP steps; NULL for a normal macro */
	const char                   *name;     /* DT node name (§24 app round-trip);
						 * NULL => unnamed (no TBL_NAMES entry) */
};

/* DT_FOREACH_PROP_ELEM element macros for a &macro_ node's `steps` (keymap-dsl
 * §5.5), one array entry each. A step naming another macro (<&macro_x> or
 * <&type_x>, known by its compatible) is a CALL whose arg is that node's
 * DT_DEP_ORD until remappr_build_composites() patches in its macro index. A
 * 0-cell step (&mpause) has no param0, so arg 0; a bare &key has no
 * `macro-op`, so TAP. */
#define REMAPPR_DT_STEP_TARGET_(node, prop, idx) DT_PHANDLE_BY_IDX(node, prop, idx)
#define REMAPPR_DT_STEP_IS_CALL_(node, prop, idx)                                   \
	(DT_NODE_HAS_COMPAT(REMAPPR_DT_STEP_TARGET_(node, prop, idx), remappr_macro) || \
	 DT_NODE_HAS_COMPAT(REMAPPR_DT_STEP_TARGET_(node, prop, idx), remappr_type))
#define REMAPPR_DT_MACRO_STEP_ARG(node, prop, idx)                                  \
	(uint16_t)(REMAPPR_DT_STEP_IS_CALL_(node, prop, idx)                        \
			   ? DT_DEP_ORD(REMAPPR_DT_STEP_TARGET_(node, prop, idx))   \
			   : DT_PHA_BY_IDX_OR(node, prop, idx, param0, 0)),
#define REMAPPR_DT_MACRO_STEP_OP(node, prop, idx)                                   \
	(uint8_t)(REMAPPR_DT_STEP_IS_CALL_(node, prop, idx)                         \
			  ? REMAPPR_MACRO_CALL                                      \
			  : DT_PROP_OR(REMAPPR_DT_STEP_TARGET_(node, prop, idx), macro_op, 0)),

/* Per-composite resolved pool offset, keyed by ord (widest-first: 12 bytes). */
// pattern-check: skip reordering a POD result struct's fields to drop padding
struct remappr_comp_res {
	uint32_t ord;
	uint16_t mods;
	uint16_t sub_index;
	uint16_t macro_index;
	uint8_t  type;
	uint8_t  sub_count;
};

/* Output pools + caps handed to remappr_build_composites(). */
struct remappr_comp_pools {
	struct remappr_behavior   *subs;
	uint16_t                   subs_cap;
	struct remappr_macro      *macros;
	uint16_t                   macros_cap;
	struct remappr_macro_step *steps;
	uint16_t                   steps_cap;
};

/* Lay every composite in @p defs (ndefs elements) into @p pools, recording each
 * one's resolved offset in @p res[0 .. ndefs). &macro_ becomes a macros[] /
 * steps[] entry (each step's op from `mops`, defaulting to TAP); &multitap_ /
 * &modswap_ become subs[] (mapped via remappr_map_action). A second pass patches
 * any sub that is itself a composite (nested §5.5), and each macro CALL step's
 * ord to its target's macro index, so def order is free.
 * Reports the used sub / macro counts. Writes stop short of any pool cap (a
 * correctly DT-sized pool never hits it). */
void remappr_build_composites(const struct remappr_comp_def *defs, size_t ndefs,
			      const struct remappr_comp_pools *pools,
			      struct remappr_comp_res *res,
			      uint16_t *out_num_subs, uint16_t *out_num_macros);

/* True for behavior types that resolve through the composite pools. */
bool remappr_is_composite(uint8_t type);

/* Patch a layer cell that references a composite (matched by @p ord) from
 * @p res[0 .. nres): a MACRO cell gets tap = macro index; TAP_DANCE / MOD_MORPH
 * get sub_index / sub_count (and MOD_MORPH its hold mods). No-op when ord is
 * not found. */
void remappr_fill_composite(struct remappr_behavior *b, uint32_t ord,
			    const struct remappr_comp_res *res, size_t nres);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_KEYMAP_PARSE_H_ */
