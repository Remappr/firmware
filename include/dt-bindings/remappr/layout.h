/*
 * Remappr physical-layout DSL macros (keymap-dsl §6) for the `placement` and
 * `wiring` phandle-arrays of a `remappr,keymap` node.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * `placement` is a phandle-array of "place tokens". KEY() drops a key at the
 * running grid cursor; override tokens after it set absolute position, size and
 * rotation. Every token carries exactly one cell (a uniform `#place-cells = <1>`
 * so the array is trivial to walk); a token's role is its `kind` property, read
 * by the firmware. KEY() leads each key with the &at marker (cell ignored); the
 * &x/&y/&w/&h/&rot/&rotx/&roty tokens that follow carry the override value:
 *
 *   placement = <
 *       KEY() KEY() KEY()                  // three auto-placed 1u keys
 *       KEY(&x 5 &y 0 &w 2)                // explicit, off-grid, 2u wide
 *   >;
 *
 * The tokens expand bare (no per-key < >), so the whole array is ONE phandle-
 * array < ... > — the standard devicetree form (adjacent < > groups need commas;
 * one < > does not). Values are whole key-units (&w 2 = 2.0u) and whole degrees;
 * the firmware
 * scales to centi-units / centi-degrees for the wire. The token labels (at,
 * skip, x, y, w, h, rot, rotx, roty, cell) are defined once in the shared
 * dts/remappr/keymap-tokens.dtsi that every board overlay includes.
 *
 * No external-firmware / external-firmware identifiers appear here (keymap-dsl §0).
 */

#ifndef DT_BINDINGS_REMAPPR_LAYOUT_H_
#define DT_BINDINGS_REMAPPR_LAYOUT_H_

/* Placement-token discriminators: the `kind` property on each token node, read
 * by the firmware to interpret that element's cell. ONE source shared by the
 * token table (dts/remappr/keymap-tokens.dtsi) and the C parser
 * (app/keyboard_node) — so the vocabulary never desyncs. */
#define REMAPPR_PLACE_AT   0  /* start a key at the running grid cursor    */
#define REMAPPR_PLACE_SKIP 1  /* GAP: advance the cursor, place nothing     */
#define REMAPPR_PLACE_X    2  /* absolute column (key-units)                */
#define REMAPPR_PLACE_Y    3  /* absolute row (key-units)                   */
#define REMAPPR_PLACE_W    4  /* width (key-units)                          */
#define REMAPPR_PLACE_H    5  /* height (key-units)                         */
#define REMAPPR_PLACE_ROT  6  /* rotation (whole degrees, clockwise)        */
#define REMAPPR_PLACE_ROTX 7  /* rotation pivot X (key-units)               */
#define REMAPPR_PLACE_ROTY 8  /* rotation pivot Y (key-units)               */

/* The one primitive: a key entry is the hidden &at marker (its cell is unused,
 * so it is 0) followed by zero or more override tokens. Tokens expand bare —
 * the overlay wraps the whole array in one < > (see file header). Everything
 * else is sugar defined in terms of KEY(), so there is a single implementation. */
#define KEY(...)     &at 0 __VA_ARGS__

/* Advance the grid cursor without placing a key (explicit hole; optional — see
 * the per-row `rows` auto-wrap in §6.1). */
#define GAP          &skip 0

/* Size / rotation convenience wrappers (whole key-units, whole degrees). */
#define KW(w)        KEY(&w (w))
#define KH(h)        KEY(&h (h))
#define KWH(w, h)    KEY(&w (w) &h (h))
#define KR(r)        KEY(&rot (r))
#define KRO(r, rx, ry) KEY(&rot (r) &rotx (rx) &roty (ry))

/* Matrix-cell -> position for the `wiring` phandle-array (§7, Phase 3). The
 * &cell token carries the (row, col) it ties to a position; its ordinal in
 * `wiring` is the position index. Unused until P3 (the &cell token node ships
 * with that phase); defined here so the one header carries the whole vocabulary. */
#define CELL(row, col) &cell (row) (col)

#endif /* DT_BINDINGS_REMAPPR_LAYOUT_H_ */
