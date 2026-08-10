/*
 * Remappr on-device autocorrect — dictionary format + matcher (§5.2-E).
 *
 * REMAPPR_BH_AUTOCORRECT already toggles the engine flag and fires its callback;
 * this is the corrector behind it. Pure C over a caller-owned buffer: no kernel
 * dependency, no allocation, so it unit-tests on native_sim and the dictionary
 * can be used IN PLACE inside the config blob rather than copied to RAM.
 *
 * ---- Dictionary format (v1) --------------------------------------------------
 *
 * A trie over the typo spellings stored REVERSED, because the matcher only ever
 * knows the text typed SO FAR: walking newest-character-first turns "did the
 * user just finish a known typo?" into a plain root-down descent, with no
 * rescanning of the buffer per candidate length.
 *
 * Every node is byte-aligned and self-describing:
 *
 *   u8  header      bit7 = this node ends a typo, bits0-6 = child count (0..127)
 *   if (header & MATCH):
 *     u8  backspaces  characters to delete before typing the replacement
 *     u8  repl_len    replacement length in bytes (0 = delete only)
 *     u8  repl[repl_len]
 *   child_count x:
 *     u8  ch          next character walking BACKWARD through the typed text
 *     u16 offset      absolute byte offset of the child node, little-endian
 *
 * Children are sorted ascending by `ch` so a lookup is a bounded scan (child
 * counts are tiny — an alphabet slice, not the alphabet) and so an encoder has
 * one canonical output for a given dictionary.
 *
 * Offsets are absolute from the start of the dictionary, so a node can be shared
 * by several parents (a suffix-compressing encoder gets that for free) and the
 * whole thing stays position-independent.
 *
 * The dictionary arrives from the HOST inside a config blob, so it is UNTRUSTED:
 * remappr_autocorrect_validate() must pass before any lookup, and the matcher
 * re-checks every bound anyway.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_AUTOCORRECT_H_
#define REMAPPR_AUTOCORRECT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Node header bit marking "a typo ends here". */
#define REMAPPR_AUTOCORRECT_MATCH_BIT 0x80U
/** Maximum children per node (the header's low 7 bits). */
#define REMAPPR_AUTOCORRECT_MAX_CHILDREN 0x7FU

/**
 * Longest typo the matcher can recognise. Also the size of the typed-character
 * history it keeps, since a typo longer than the history could never be matched
 * — a dictionary entry that exceeds this is rejected at validation rather than
 * silently never firing.
 */
#ifndef REMAPPR_AUTOCORRECT_MAX_TYPO
#define REMAPPR_AUTOCORRECT_MAX_TYPO 24
#endif

/** One fired correction: delete @p backspaces characters, then type @p repl. */
struct remappr_autocorrect_match {
	/** Characters to delete (never exceeds the matched typo's length). */
	uint8_t backspaces;
	/** Replacement bytes, pointing INTO the caller's dictionary buffer. */
	const uint8_t *repl;
	/** Replacement length; 0 means "delete only". */
	uint8_t repl_len;
};

/**
 * Matcher state: the recent typed characters plus the dictionary it walks.
 * Caller-allocated and flat, so an engine can embed it. The dictionary buffer
 * must outlive the matcher (in the config blob it does).
 */
struct remappr_autocorrect {
	const uint8_t *dict;
	size_t dict_len;
	/** Ring of recent characters, newest at (head - 1) mod size. */
	uint8_t hist[REMAPPR_AUTOCORRECT_MAX_TYPO];
	uint8_t head;
	/** Characters currently buffered (saturates at the ring size). */
	uint8_t depth;
};

/**
 * Validate an untrusted dictionary: every offset in range, every node's declared
 * children and replacement inside the buffer, children strictly ascending, and
 * no typo deeper than REMAPPR_AUTOCORRECT_MAX_TYPO. Cycles are rejected
 * implicitly — a child offset must be strictly greater than its parent's, which
 * also makes the format a DAG and bounds the walk.
 *
 * @return true when the dictionary is safe to match against. An empty buffer is
 *         valid and matches nothing, so a board can ship no dictionary.
 */
bool remappr_autocorrect_validate(const uint8_t *dict, size_t len);

/**
 * Bind a validated dictionary and clear the typed history. Passing dict = NULL
 * or len = 0 leaves a matcher that never fires, which is how the feature stays
 * inert until a dictionary is authored.
 */
void remappr_autocorrect_init(struct remappr_autocorrect *ac, const uint8_t *dict,
			      size_t len);

/**
 * Drop the typed history — call at a word boundary, a cursor move, or any event
 * that makes the preceding characters no longer contiguous with the next one.
 * Without it the matcher would happily bridge across a space and "correct" text
 * the user never typed as one word.
 */
void remappr_autocorrect_reset(struct remappr_autocorrect *ac);

/**
 * Feed one typed character and report whether a correction fires.
 *
 * @p ch is a raw byte in the dictionary's own alphabet (the caller maps HID
 * usages to it), so case folding and layout are the caller's policy, not this
 * module's.
 *
 * On a match the LONGEST entry wins: the walk continues past a shorter match so
 * a dictionary can hold both "teh" and a longer phrase ending in it.
 *
 * @return true when @p out was filled. The history is NOT cleared — the caller
 *         applies the correction and then decides (typically reset(), since the
 *         replacement changes what precedes the cursor).
 */
bool remappr_autocorrect_feed(struct remappr_autocorrect *ac, uint8_t ch,
			      struct remappr_autocorrect_match *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_AUTOCORRECT_H_ */
