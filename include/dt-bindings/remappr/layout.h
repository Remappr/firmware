/*
 * Remappr physical-layout DSL macros (keymap-dsl §6) for the `placement` and
 * `wiring` phandle-arrays of a `remappr,keymap` node.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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
 * No identifiers from other firmware appear here (keymap-dsl §0).
 */

#ifndef DT_BINDINGS_REMAPPR_LAYOUT_H_
#define DT_BINDINGS_REMAPPR_LAYOUT_H_

/* Placement-token discriminators: the `kind` property on each token node, read
 * by the firmware to interpret that element's cell. ONE source shared by the
 * token table (dts/remappr/keymap-tokens.dtsi) and the C parser
 * (app/remappr/src/node/keyboard) — so the vocabulary never desyncs. */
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

/* ---- Matrix wiring (keymap-dsl §7) --------------------------------------
 *
 * One source for the matrix. A board lists its keys as a CELL(row, col) stream
 * (ordinal == engine position); REMAPPR_MATRIX_KEYMAP() turns that into the
 * Zephyr `input-keymap` with code = REMAPPR_KB_POS_BASE + position, so a matrix
 * event's code carries its position directly (firmware maps code - BASE). No
 * INPUT_KEY_* and no hand-synced second copy — the keycode lives only in the
 * layer `actions`.
 *
 * The position base sits above the Linux INPUT_KEY_* range so off-matrix inputs
 * (an onboard button, encoders) that keep their INPUT_KEY_* codes never collide
 * with a matrix position. Using REMAPPR_MATRIX_KEYMAP requires the overlay to
 * include <zephyr/sys/util_macro.h> (FOR_EACH_IDX) and the Zephyr keymap.h
 * (MATRIX_KEY).
 *
 *   keymap = <REMAPPR_MATRIX_KEYMAP(CELL(0, 0), CELL(0, 1),
 *                                   CELL(1, 0), CELL(1, 1))>;  // positions 0..3
 */
#define CELL(row, col) (row, col)

/* Engine-position code base for matrix events: above INPUT_KEY_MAX (0x2ff) and
 * the bench synthetic range, below the 16-bit MATRIX_KEY code width. */
#define REMAPPR_KB_POS_BASE 0x1000

/* Internals: unpack a CELL pair into MATRIX_KEY(row, col, BASE + ordinal).
 *
 * CELL(row, col) is the board's LOGICAL wiring; the ordinal in the stream IS the
 * engine position. The keymap is ALWAYS authored in natural (row, col) order — no
 * transpose, no scan-direction variants — because scan direction is a runtime
 * property of the matrix node (`diode-direction` on a remappr,kbd-matrix node),
 * and that driver normalizes its events to logical (row, col) before handing them
 * to this input-keymap. So the same keymap serves col2row and row2col boards. */
#define REMAPPR_CELL_ROW(row, col) row
#define REMAPPR_CELL_COL(row, col) col
#define REMAPPR_WIRE_ONE(idx, cell)                                            \
	MATRIX_KEY(REMAPPR_CELL_ROW cell, REMAPPR_CELL_COL cell,               \
		   REMAPPR_KB_POS_BASE + (idx))

/* Expand a CELL(row,col) stream into a Zephyr input-keymap (code = position). */
#define REMAPPR_MATRIX_KEYMAP(...) FOR_EACH_IDX(REMAPPR_WIRE_ONE, (), __VA_ARGS__)

#endif /* DT_BINDINGS_REMAPPR_LAYOUT_H_ */
